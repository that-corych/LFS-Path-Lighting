"""Run LFS renderer fixtures on a Vulkan adapter (a software adapter is sufficient)."""
import math
import os
import re
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

import wgpu

from compile_shaders import embedded_shader

ROOT = Path(__file__).resolve().parents[1]
# Point this at a second checkout to run the integration fixtures on its shaders.
SRC = Path(os.environ.get("LFS_TEST_SOURCE", ROOT)) / "src"
# The same fixtures can also be run against protocol 6/7 source checkouts.
PROTOCOL = int(re.search(r"\bversion\s*=\s*(\d+)", (SRC / "bridge.hpp").read_text())[1])
DXC = os.environ.get("DXC", "dxc")


def spirv(source):
    with tempfile.TemporaryDirectory() as folder:
        hlsl = Path(folder) / "test.hlsl"
        out = hlsl.with_suffix(".spv")
        hlsl.write_text(source)
        subprocess.run([DXC, "-spirv", "-T", "cs_6_0", "-E", "main",
                        "-fvk-u-shift", "8", "0", "-fvk-b-shift", "16", "0", "-fvk-s-shift", "24", "0",
                        str(hlsl), "-Fo", str(out)], check=True)
        return out.read_bytes()


def pack(values, fmt):
    return struct.pack(f"<{len(values)}{fmt}", *values)


def float_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


class Dispatch:
    def __init__(self, device, source):
        self.device = device
        module = device.create_shader_module(code=spirv(source))
        self.pipe = device.create_compute_pipeline(layout="auto", compute={"module": module, "entry_point": "main"})
        self.entries = []

    def bind(self, slot, resource):
        self.entries.append({"binding": slot, "resource": resource})

    def texture(self, slot, size, fmt, data=None):
        usage = wgpu.TextureUsage
        flags = usage.COPY_SRC | usage.STORAGE_BINDING if data is None else usage.COPY_DST | usage.TEXTURE_BINDING
        tex = self.device.create_texture(size=size, format=fmt, usage=flags)
        if data is not None:
            self.device.queue.write_texture({"texture": tex}, data, {"bytes_per_row": len(data) // size[1]}, size)
        self.bind(slot, tex.create_view())
        return tex

    def constants(self, data):
        cb = self.device.create_buffer_with_data(data=data, usage=wgpu.BufferUsage.UNIFORM)
        self.bind(16, {"buffer": cb})

    def run(self, groups):
        bindings = self.device.create_bind_group(layout=self.pipe.get_bind_group_layout(0), entries=self.entries)
        encoder = self.device.create_command_encoder()
        compute = encoder.begin_compute_pass()
        compute.set_pipeline(self.pipe)
        compute.set_bind_group(0, bindings)
        compute.dispatch_workgroups(*groups)
        compute.end()
        self.device.queue.submit([encoder.finish()])


class RendererTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        adapter = wgpu.gpu.request_adapter_sync()
        print("Fixture adapter:", adapter.info["device"], flush=True)
        cls.device = adapter.request_device_sync(required_features=["texture-adapter-specific-format-features"],
                                                 required_limits={"max-storage-textures-per-shader-stage": 7})

    def pixel(self, tex, x, y, fmt):
        n = struct.calcsize(fmt)
        data = self.device.queue.read_texture({"texture": tex, "origin": (x, y, 0)}, {"bytes_per_row": n}, (1, 1, 1))
        return struct.unpack(fmt, data)

    def test_prepare_grazing_plane(self):
        # A two-cell impulse lies three native pixels away across the change in
        # row spacing. Its contribution should depend only on the spatial kernel.
        full, low, center = 1081, 541, 269
        native = lambda row: ((12 * row + 3) * full) // (12 * low)
        job = Dispatch(self.device, embedded_shader(SRC, "prepare.hpp", "ngxInputs"))
        size = (1, low, 1)
        job.texture(0, (1, full, 1), "rgba32float", pack([0, 0, 0, 1] * full, "f"))
        # A second tap across a depth step must stay out of the road filter.
        step_row = 410
        impulse = [v for row in range(low) for v in [float(row in (center + 2, step_row))] * 3 + [0]]
        job.texture(1, size, "rgba32uint" if PROTOCOL >= 8 else "rgba32float", pack(impulse, "f"))
        job.texture(2, size, "rgba32float", pack([1, 1, 1, 1] * low, "f"))
        job.texture(3, size, "rgba32float", pack([0, 0, 0, 1] * low, "f"))
        guide = []
        for row in range(low):
            depth = max(0.0001, 0.01 + (native(row) - native(center)) * 0.0004)
            if row >= step_row - 4:
                depth = 0.1 if row < step_row else 0.3
            guide.extend([float_bits(depth), 4192256, 0, 0])
        job.texture(4, size, "rgba32uint", pack(guide, "I"))
        job.texture(5, size, "rg32float", pack([0, 0] * low, "f"))
        formats = ["rgba32float", "r32float", "rg32float", "rgba32float", "rgba32float", "rgba32float", "r32float"]
        outputs = [job.texture(8 + i, size, fmt) for i, fmt in enumerate(formats)]
        job.constants(struct.pack("<4I28f", 3, 3, 1, full, *([0] * 24 + [1] * 4)))
        job.run((1, (low + 7) // 8))
        measured = self.pixel(outputs[0], 0, center, "<4f")[0]
        expected = math.exp(-0.19 * 4) / sum(math.exp(-0.19 * j * j) for j in range(-2, 3))
        self.assertAlmostEqual(measured, expected, delta=1e-5)
        self.assertLess(self.pixel(outputs[0], 0, step_row - 2, "<4f")[0], 1e-5)

    def msaa_texture(self, values, width):
        # Populate every sample separately so MSAA sample order and depth
        # mismatch cases exercise Texture2DMS.Load in the actual gather shader.
        device = self.device
        module = device.create_shader_module(code="""
            @group(0) @binding(0) var<storage, read> values: array<vec4f>;
            @vertex fn vs(@builtin(vertex_index) id: u32) -> @builtin(position) vec4f {
                return vec4f(select(-1., 3., id == 2u), select(-1., 3., id == 1u), 0., 1.);
            }
            @fragment fn fs(@builtin(position) p: vec4f, @builtin(sample_index) i: u32) -> @location(0) vec4f {
                return values[4u * u32(p.x) + i];
            }""")
        pipeline = device.create_render_pipeline(layout="auto", vertex={"module": module, "entry_point": "vs"},
            multisample={"count": 4}, fragment={"module": module, "entry_point": "fs", "targets": [{"format": "rgba16float"}]})
        buf = device.create_buffer_with_data(data=pack(values, "f"), usage=wgpu.BufferUsage.STORAGE)
        group = device.create_bind_group(layout=pipeline.get_bind_group_layout(0), entries=[{"binding": 0, "resource": {"buffer": buf}}])
        tex = device.create_texture(size=(width, 1, 1), sample_count=4, format="rgba16float",
                                    usage=wgpu.TextureUsage.RENDER_ATTACHMENT | wgpu.TextureUsage.TEXTURE_BINDING)
        encoder = device.create_command_encoder()
        render = encoder.begin_render_pass(color_attachments=[{"view": tex.create_view(), "resolve_target": None,
            "load_op": "clear", "store_op": "store", "clear_value": (0, 0, 0, 0)}])
        render.set_pipeline(pipeline)
        render.set_bind_group(0, group)
        render.draw(3)
        render.end()
        device.queue.submit([encoder.finish()])
        return tex

    def test_gather_msaa(self):
        # Each entry gives scene depth, marker center depth, normal, albedo
        # and captured hardware depth. The last sample belongs to an occluder.
        # Binary16-exact inputs make texture writes identical across drivers.
        road = (1/64, 1/128, 7, 0.25, 1/64)
        curb = (1/32, 1/128 + 1/32768, 8, 0.75, 1/32)
        hidden = (1/8, 1/16, 9, 1, 1/16)
        smooth_road = (road[0], road[1], 6, 0.25, road[4])
        sky = (0, 0, 0, 0, 0)
        samples = [road, curb, road, hidden]
        pixels = [samples, samples[1:] + samples[:1], [sky, hidden, sky, sky], [road] * 4,
                  [road, smooth_road, smooth_road, road]]
        size = (len(pixels), 1, 1)
        inputs = [[] for _ in range(7)]
        for pixel in pixels:
            for scene, center, normal, albedo, captured in pixel:
                channels = [(scene,), (center, normal), (albedo, albedo, albedo, 1),
                            (0, 0, 0, 1), (albedo, albedo, albedo, 1), (0, 0, albedo, 0), (captured,)]
                for values, channel in zip(inputs, channels):
                    values.extend((*channel, *([0] * (4 - len(channel)))))
        job = Dispatch(self.device, "#define MULTI 1\n" + embedded_shader(SRC, "shaders.hpp", "gatherSource"))
        for slot, values in enumerate(inputs):
            job.bind(slot, self.msaa_texture(values, size[0]).create_view())
        guide, surface, opaque, motion = [job.texture(8 + i, size, fmt) for i, fmt in
                                          enumerate(["rgba32uint", "rgba32float", "rgba32float", "rg32float"])]
        if PROTOCOL >= 8:
            mask = job.texture(12, (1, 1, 1), "rg32uint")
        job.constants(struct.pack("<4I", 6, 6, size[0], 1))
        job.run((1, 1))
        if PROTOCOL >= 8:
            self.assertEqual(self.pixel(mask, 0, 0, "<2I"), (0b11011, 0))
        for x, (depth, normal, albedo, coverage) in enumerate([(curb[1], 8, 0.75, 0.25)] * 2 +
                                                                [(hidden[0], 0, 0, 0), (road[1], 7, 0.25, 1),
                                                                 (road[1], 7, 0.25, 1)]):
            with self.subTest(pixel=x):
                self.assertEqual(self.pixel(guide, x, 0, "<4I")[:2], (float_bits(depth), normal))
                self.assertEqual(self.pixel(surface, x, 0, "<4f")[0], albedo)
                self.assertEqual(self.pixel(opaque, x, 0, "<4f")[3], coverage)
                self.assertEqual(self.pixel(motion, x, 0, "<2f")[0], albedo)

    def test_stationary_disocclusion(self):
        # Invoke the production spatial pixel shader at pixel centers. Only
        # the entry-point adapter and output buffer are specific to the test.
        body = embedded_shader(SRC, "stability.hpp", "stabilitySource")
        job = Dispatch(self.device, "#define main stabilize\n" + body + """
            #undef main
            RWStructuredBuffer<float4> corrections : register(u0);
            [numthreads(1,1,1)] void main(uint x : SV_DispatchThreadID) {
                corrections[x] = stabilize(float4(x+0.5, 0.5, 0, 1)).correction;
            }""")
        size = (5, 1, 1)
        for slot in (0, 1, 5):
            job.texture(slot, size, "rgba16float", pack([1, 1, 1, 1] * 5, "e"))
        # At pixel 3 a quarter-pixel reprojection has the right depth and
        # zero correction. Its same-pixel history is on the wrong surface.
        colors = (1, 1, 1, 1, -3)
        depths = (0.0625, 0.125, 0, 0.0625, 0.3125)
        history = [v for c, z in zip(colors, depths) for v in (c, c, c, z)]
        job.texture(2, size, "rgba16float", pack(history, "e"))
        job.texture(3, size, "rgba32uint", pack([float_bits(0.125), 7, 0, 0] * 5, "I"))
        job.texture(4, size, "rg32float", pack([0, 0] * 3 + [0.1, 0, 0, 0], "f"))
        job.constants(pack([5, 1, 1, 1], "f"))
        job.bind(24, self.device.create_sampler(mag_filter="linear", min_filter="linear"))
        buf = self.device.create_buffer(size=5*16, usage=wgpu.BufferUsage.STORAGE | wgpu.BufferUsage.COPY_SRC)
        job.bind(8, {"buffer": buf})
        job.run((5,))
        pixels = list(struct.iter_unpack("<4f", self.device.queue.read_buffer(buf)))
        for pixel, expected in zip(pixels, [0, 0.993, 0, 0, 0]):
            self.assertAlmostEqual(pixel[0], expected, delta=1e-5)

    def test_primary_ray_origins(self):
        # Construct reversed Z for a road at view-space y=-1 independently of
        # the shader. Project its reconstructed origin back to the native pixel.
        shader = (SRC / "surface.hlsli").read_text() + (ROOT / "tests/ray_origins.hlsl").read_text()
        job = Dispatch(self.device, shader)
        fixtures = bytearray()
        expected = []
        for width, height in ((3440, 1440), (1921, 1081)):
            for num, den, grid in ((1, 3, 3), (1, 2, 2), (58, 100, 2), (2, 3, 2), (1, 1, 1)):
                w, h = (width*num + den-1)//den, (height*num + den-1)//den
                for phase_y in range(grid):
                    for phase_x in range(grid):
                        px, py = (2*phase_x+1)*6//grid, (2*phase_y+1)*6//grid
                        for x, y in ((0, h//2+1), (w//2, h//2+2), (w-1, h-1)):
                            u = math.floor((x + px/12) * width/w) + 0.5
                            v = math.floor((y + py/12) * height/h) + 0.5
                            depth = 0.1 * (2*v/height - 1) / 2
                            fixtures.extend(struct.pack("<8I2f", x, y, width, height, w, h, px, py, depth, 0))
                            expected.append((width, u))
        inputs = self.device.create_buffer_with_data(data=fixtures, usage=wgpu.BufferUsage.STORAGE)
        outputs = self.device.create_buffer(size=16*len(expected), usage=wgpu.BufferUsage.STORAGE | wgpu.BufferUsage.COPY_SRC)
        job.bind(0, {"buffer": inputs})
        job.bind(8, {"buffer": outputs})
        job.run((len(expected),))
        rows = struct.iter_unpack("<4f", self.device.queue.read_buffer(outputs))
        for (x, y, z, normal_y), (width, u) in zip(rows, expected):
            self.assertAlmostEqual(y, -1, delta=0.0002)
            self.assertAlmostEqual((x*1.5/z + 1)*width/2, u, delta=0.001)
            self.assertGreater(normal_y, 0.99)


if __name__ == "__main__":
    unittest.main(verbosity=2)

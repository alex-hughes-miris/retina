"""Headless regressions for a built hdRetina. Run with Python 3 and the path to render_usd."""

import argparse
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zlib


def png(path, width, height, bits, rgb):
    """Make an RGB test texture, without a colour profile or an image library."""
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", width, height, bits, 2, 0, 0, 0)
    rows = b"".join(b"\0" + b"".join(rgb(x, y) for x in range(width)) for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def signed_exr(path):
    """One uncompressed RGB scanline. See https://openexr.com/en/latest/OpenEXRFileLayout.html."""
    def attr(name, kind, value):
        return name + b"\0" + kind + b"\0" + struct.pack("<I", len(value)) + value

    # Each FLOAT channel has three stripes. Packing their range into a byte
    # before applying the texture transform can make the middle stripe glow.
    row = b"".join(struct.pack("<f", value) * 32 for value in (-1, 0, 500)) * 3
    box = struct.pack("<4i", 0, 0, 95, 0)
    channels = b"".join(name + b"\0" + struct.pack("<i4xii", 2, 1, 1) for name in (b"B", b"G", b"R"))
    header = b"".join((
        struct.pack("<II", 20000630, 2),
        attr(b"channels", b"chlist", channels + b"\0"),
        attr(b"compression", b"compression", b"\0"),
        attr(b"dataWindow", b"box2i", box),
        attr(b"displayWindow", b"box2i", box),
        attr(b"lineOrder", b"lineOrder", b"\0"),
        attr(b"pixelAspectRatio", b"float", struct.pack("<f", 1)),
        attr(b"screenWindowCenter", b"v2f", struct.pack("<ff", 0, 0)),
        attr(b"screenWindowWidth", b"float", struct.pack("<f", 1)),
        b"\0",
    ))
    path.write_bytes(header + struct.pack("<Qii", len(header) + 8, 0, len(row)) + row)


def stages(folder):
    # A mirrored transform preserves the local -Z axis. A normalized, collapsed bulb contributes nothing.
    (folder / "reflected.usda").write_text('''#usda 1.0
(
    subLayers = [@lamps.usda@]
    metersPerUnit = 1
    upAxis = "Y"
)
over "World" {
    over "rect" {
        double3 xformOp:scale = (-1, 1, 1)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX", "xformOp:scale"]
    }
    over "disk" {
        double3 xformOp:scale = (-1, 1, 1)
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateX", "xformOp:scale"]
    }
    def SphereLight "collapsed" {
        float inputs:radius = 1
        bool inputs:normalize = true
        double3 xformOp:scale = (0, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:scale"]
    }
    def CylinderLight "collapsedTube" {
        float inputs:length = 1
        float inputs:radius = 1
        bool inputs:normalize = false
        double3 xformOp:scale = (0, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:scale"]
    }
}
''', encoding="utf-8")
    shutil.copyfile(folder / "lamps.usda.expect", folder / "reflected.usda.expect")
    # Turn the whole stage so the camera looks straight down and +X is up in the frame.
    (folder / "overhead.usda").write_text('''#usda 1.0
(
    subLayers = [@offset.usda@]
    metersPerUnit = 0.01
    upAxis = "Y"
)
over "World" {
    matrix4d xformOp:transform = ((0,0,1,0),(1,0,0,0),(0,1,0,0),(0,0,0,1))
    uniform token[] xformOpOrder = ["xformOp:transform"]
}
''', encoding="utf-8")
    ids = [line for line in (folder / "offset.usda.expect").read_text(encoding="utf-8").splitlines() if line.startswith("prim ")]
    (folder / "overhead.usda.expect").write_text("\n".join(ids + ["normal 0.15 0.15 0 1 0\n"]), encoding="utf-8")

    # A mirrored panel with three different texture sizes and two UV sets.
    # The half-grey, 16-bit image with no profile is linear.
    png(folder / "white.png", 1, 1, 8, lambda x, y: b"\xff" * 3)
    png(folder / "grey.png", 4, 4, 16, lambda x, y: b"\x80\x00" * 3)
    png(folder / "mask.png", 64, 64, 8, lambda x, y: bytes([255 if x < 32 else 0]) * 3)
    (folder / "panel.usda").write_text('''#usda 1.0
(metersPerUnit = 1)
def Camera "Camera" {
    float2 clippingRange = (0.25, 100)
    float focalLength = 18
    float horizontalAperture = 36
    float verticalAperture = 20.25
}
def Mesh "Panel" (prepend apiSchemas = ["MaterialBindingAPI"]) {
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0,1,2,3]
    point3f[] points = [(-4,-2.25,-4),(4,-2.25,-4),(4,2.25,-4),(-4,2.25,-4)]
    double3 xformOp:scale = (-1, 1, 1)
    uniform token[] xformOpOrder = ["xformOp:scale"]
    texCoord2f[] primvars:st = [(1,0),(0,0),(0,1),(1,1)] (interpolation = "faceVarying")
    texCoord2f[] primvars:st0 = [(0,0),(1,0),(1,1),(0,1)] (interpolation = "vertex")
    uniform token subdivisionScheme = "none"
    rel material:binding = </Mat>
}
def DomeLight "Sky" {
    float inputs:intensity = 0
}
def Material "Mat" {
    token outputs:surface.connect = </Mat/Surface.outputs:surface>
    def Shader "Surface" {
        uniform token info:id = "UsdPreviewSurface"
        color3f inputs:diffuseColor.connect = </Mat/Colour.outputs:rgb>
        color3f inputs:emissiveColor.connect = </Mat/Light.outputs:rgb>
        float inputs:opacity.connect = </Mat/Mask.outputs:r>
        float inputs:opacityThreshold = 0.5
        token outputs:surface
    }
    def Shader "St" {
        uniform token info:id = "UsdPrimvarReader_float2"
        string inputs:varname = "st"
        float2 outputs:result
    }
    def Shader "Colour" {
        uniform token info:id = "UsdUVTexture"
        asset inputs:file = @white.png@
        float2 inputs:st.connect = </Mat/St.outputs:result>
        float3 outputs:rgb
    }
    def Shader "Light" {
        uniform token info:id = "UsdUVTexture"
        asset inputs:file = @grey.png@
        float4 inputs:scale = (8,4,3,1)
        float2 inputs:st.connect = </Mat/St.outputs:result>
        float3 outputs:rgb
    }
    def Shader "Mask" {
        uniform token info:id = "UsdUVTexture"
        asset inputs:file = @mask.png@
        float2 inputs:st.connect = </Mat/St.outputs:result>
        float outputs:r
    }
}
''', encoding="utf-8")
    (folder / "panel.usda.expect").write_text("prim 0.25 0.5 /Panel\nnormal 0.25 0.5 0 0 1\n", encoding="utf-8")

    # A 2:1 reduction of alternating black and white should emit the same linear light.
    # A mask with 254 rather than 255 must still cut out the right half at threshold 1.
    png(folder / "stripes.png", 4096, 2, 8, lambda x, y: bytes([255 * (x % 2)]) * 3)
    png(folder / "threshold.png", 64, 64, 8, lambda x, y: bytes([255 if x < 32 else 254]) * 3)
    (folder / "filtered.usda").write_text('''#usda 1.0
(
    subLayers = [@panel.usda@]
    metersPerUnit = 1
)
over "Mat" {
    over "Light" {
        asset inputs:file = @stripes.png@
        token inputs:sourceColorSpace = "sRGB"
    }
    over "Mask" {
        asset inputs:file = @threshold.png@
        token inputs:sourceColorSpace = "raw"
    }
    over "Surface" {
        float inputs:opacityThreshold = 1
    }
}
''', encoding="utf-8")
    shutil.copyfile(folder / "panel.usda.expect", folder / "filtered.usda.expect")

    # A three-texel colour image must preserve a two-texel mask's 50% coverage.
    # After halving three rows to one, one bright row contributes 1/3 of the light.
    png(folder / "triple.png", 3, 1, 8, lambda x, y: bytes([255]) * 3)
    png(folder / "split.png", 2, 1, 8, lambda x, y: bytes([255 if x == 0 else 0]) * 3)
    png(folder / "odd.png", 4096, 3, 8, lambda x, y: bytes([255 if y == 2 else 0]) * 3)
    (folder / "odd.usda").write_text('''#usda 1.0
(
    subLayers = [@panel.usda@]
    metersPerUnit = 1
)
over "Mat" {
    over "Colour" {
        asset inputs:file = @triple.png@
    }
    over "Light" {
        asset inputs:file = @odd.png@
        float4 inputs:scale = (12,6,4.5,1)
    }
    over "Mask" {
        asset inputs:file = @split.png@
    }
}
''', encoding="utf-8")
    shutil.copyfile(folder / "panel.usda.expect", folder / "odd.usda.expect")

    signed_exr(folder / "signed.exr")
    (folder / "signed.usda").write_text('''#usda 1.0
(
    subLayers = [@panel.usda@]
    metersPerUnit = 1
)
over "Mat" {
    over "Light" {
        asset inputs:file = @signed.exr@
        float4 inputs:scale = (1,1,1,1)
    }
    over "Mask" {
        asset inputs:file = @white.png@
    }
}
''', encoding="utf-8")
    shutil.copyfile(folder / "panel.usda.expect", folder / "signed.usda.expect")

    # A cached texture must distinguish two biases even if the first six
    # significant digits round to the same value. Both panels sample 500.
    (folder / "paired.usda").write_text('''#usda 1.0
(
    subLayers = [@signed.usda@]
    metersPerUnit = 1
)
over "Panel" {
    point3f[] points = [(0,-2.25,-4),(4,-2.25,-4),(4,2.25,-4),(0,2.25,-4)]
    texCoord2f[] primvars:st = [(0.8,0),(0.9,0),(0.9,1),(0.8,1)]
}
over "Mat" {
    over "Light" {
        float4 inputs:scale = (2048,2048,2048,1)
        float4 inputs:bias = (-1024000,-1024000,-1024000,0)
    }
}
def Mesh "Other" (prepend references = </Panel>) {
    double3 xformOp:translate = (4,0,0)
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:scale"]
    rel material:binding = </Bright>
}
def Material "Bright" (prepend references = </Mat>) {
    over "Light" {
        float4 inputs:bias = (-1023999,-1023999,-1023999,0)
    }
}
''', encoding="utf-8")
    (folder / "paired.usda.expect").write_text("prim 0.25 0.5 /Panel\nprim 0.75 0.5 /Other\n", encoding="utf-8")

    # The automatic camera must fit the floor across the narrower axis, too.
    shutil.copyfile(folder / "zup_cm.usda", folder / "portrait.usda")
    (folder / "portrait.usda.expect").write_text(
        "prim 0.5 0.5 /World/Pillar\nprim 0.01 0.55 -\nprim 0.99 0.55 -\n", encoding="utf-8")


def check_panel(path):
    # Read linear light. Both 1 and 4 would appear white in the PPM.
    with path.open("rb") as f:
        if [f.readline().strip() for _ in range(3)] != [b"PF", b"480 270", b"-1.0"]:
            raise ValueError("Unexpected panel PFM header")
        data = f.read()
    if len(data) != 480 * 270 * 12:
        raise ValueError(f"{path.name} has an unexpected length")
    if path.stem == "paired":
        samples = [(120, (0, 0, 0)), (360, (1, 1, 1))]
    elif path.stem == "signed":
        samples = [(80, (0, 0, 0)), (240, (0, 0, 0)), (400, (500, 500, 500))]
    else:
        samples = [(x, (4, 2, 1.5) if x < 240 else (0, 0, 0)) for x in (120, 210, 270, 360)]
    for x, expected in samples:
        got = struct.unpack_from("<fff", data, (135 * 480 + x) * 12)
        if not all(math.isclose(a, b, rel_tol=0.02, abs_tol=0.001) for a, b in zip(got, expected)):
            raise ValueError(f"{path.name} at x={x}: expected {expected}, got {got}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("render_usd", type=Path)
    parser.add_argument("--tracer", choices=["auto", "compute", "rays", "ser"], default="auto")
    parser.add_argument("--materialx", action="store_true",
                        help="also render materialx/stage/mtlx.usda: needs hdRetina built with MaterialX, and glslang on PATH")
    args = parser.parse_args()
    binary = args.render_usd.resolve(strict=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("HDRETINA_TEST_")}
    env["HDRETINA_TEST_TRACER"] = args.tracer
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp) / "assets"
        shutil.copytree(Path(__file__).parent / "assets", folder)
        stages(folder)
        panels = ("panel", "filtered", "odd", "signed", "paired")
        names = ("cubes", "zup_cm", "textured", "triangles", "offset", "lamps", "shaped",
                 "reflected", "overhead", "portrait") + panels
        for name in names:
            print(f"Testing {name} with {args.tracer}", flush=True)
            opts = env.copy()
            if name == "offset":
                opts.update(HDRETINA_TEST_REUSE="1")
            if name in panels:
                opts.update(HDRETINA_TEST_PFM=name + ".pfm")
            if name == "panel":
                opts.update(HDRETINA_TEST_UV="1")
            camera = ["480", "360", "/World/cam"] if name in ("lamps", "shaped", "reflected") else ["480", "270"]
            if name == "portrait":
                camera = ["270", "480"]
            if not (folder / (name + ".usda.expect")).is_file():
                raise FileNotFoundError(name + ".usda.expect")
            subprocess.run([binary, name + ".usda", name + ".ppm", *camera], cwd=folder, env=opts, check=True)
            if name in panels:
                check_panel(folder / (name + ".pfm"))
        if args.materialx:
            # The delegate generates and compiles the shaders of the stage's networks, in a cache of its own.
            print(f"Testing mtlx with {args.tracer}", flush=True)
            stage = Path(__file__).parent.parent / "materialx" / "stage"
            opts = dict(env, HDRETINA_MATERIALX="1", HDRETINA_MATERIALX_CACHE=str(Path(tmp) / "materialx"))
            subprocess.run([binary, "mtlx.usda", str(Path(tmp) / "mtlx.ppm"), "480", "270"], cwd=stage, env=opts, check=True)
    print(f"All {len(names) + int(args.materialx)} stages passed.")


if __name__ == "__main__":
    main()

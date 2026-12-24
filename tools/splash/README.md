# Splash tools

Tools behind the optional start-up splash (`include/vgx_splash.h`). A game
calls `vgxSplashRun(NULL)` after `vgxInit` to show the Vita GX logo,
extruded in 3D, spinning for about 3 seconds. Games that never call it
don't link any of it.

## logo2mesh.py: logo to mesh

```sh
python3 tools/splash/logo2mesh.py docs/logo-dark.png src/vgx_splash_mesh.h [--obj logo.obj]
```

Needs Python 3 with numpy and Pillow. It splits the logo into its white
and blue parts by colour, traces each outline (marching squares),
simplifies it (Douglas-Peucker, `--tol`, default 1.1 px), fills the faces
(ear clipping, holes such as the "a" bridged in) and extrudes them
(`--depth`, default 0.11 with the logo 2 units wide). Side walls get
smoothed normals where the outline bends less than `--smooth` degrees
(default 40), hard edges elsewhere. Each vertex takes the logo's own colour,
sampled just inside the outline.

Output with the defaults: 740 vertices, 612 triangles, 15,512 bytes
(16-byte vertices: S16N position, S8N normal, RGBA8 colour; 16-bit
indices). `--obj` also writes a Wavefront OBJ to look at in Blender.

## preview.c: see it on the PC

```sh
cc -std=gnu11 -O2 -Iinclude -Itools/gxptool -o splash_preview \
   tools/splash/preview.c src/vgx_splash_pose.c tools/gxptool/gxp.c \
   tools/gxptool/usse.c tools/gxptool/eval.c -lm
mkdir -p out && ./splash_preview shaders/vgx_splash_f.gxp spin 3.0 20 out 960 2
```

Renders PPM frames with the library's own mesh and animation
(`src/vgx_splash_pose.c`), a small rasterizer with depth test and back-face
culling as `VGX_CULL_BACK`, the vertex shader's maths in C, and the real
fragment shader (`shaders/vgx_splash_f.gxp`) run on every pixel by
gxptool's host evaluator. Arguments: fragment shader, `spin` or `settle`,
seconds, frames per second, output folder, width, supersampling (2 as
the library does it, 1 for none). It prints the logo's bounds on screen
over the whole animation; the library's anti-aliasing area (`AA_*` in
`src/vgx_splash.c`) must cover them.

## Shaders

`shaders/vgx_splash_v.cg` and `shaders/vgx_splash_f.cg`, built with vcg
(`vcg shaders/vgx_splash_f.cg -o shaders/vgx_splash_f.gxp`). The vcg tests
check that they still build to the committed `.gxp` files and behave as
their Cg source. Lighting: a key light from the upper left and a cool fill
from the right, each with a tight specular glint, a blue rim on the
edges, all on top of the logo's own colours.

# Video: the native renderer

How the picture is drawn is satrecomp's own: `satrecomp/video/`. The renderer knows no machine: it reads
the video chips' memory where the machine keeps it, is told every register write (and decodes the registers
itself, `regs.cpp`), and is called where the hardware does something: the VDP1 erasing and swapping its
framebuffers and going through its command table, the VDP2 showing a line. On satrecomp's machine
(`machine/vdp.cpp`) that is all there is. On the reference build (`make ref`) `ymir_adapter.*` connects it
to Ymir's video chips and offers Ymir's software renderer as the reference to compare with
(`SATRECOMP_VIDEO=check`; `--video-stats` exists there only).

## What a game asks for

`--video-stats` sums up what the game asked of the video hardware over a run: VDP1 commands by kind
and drawing mode, VDP2 screens and settings. `SATRECOMP_VDP1_INFO=1` prints the VDP1's framebuffer
setup, clipping and a frame's command totals every 500 frames.

Fighting Vipers, 15,000 frames of menus and fights:

- VDP1: a 352x224 framebuffer, erased and swapped every frame. About 544 commands a frame (most 663):
  88% distorted sprites with RGB textures and Gouraud shading (the characters and stages are textured
  quads), 8% flat polygons, 3% 16-colour sprites (colour bank), a few mesh sprites, scaled sprites and
  lines. Transparent pixels and end codes on, high speed shrink on. No half transparency, no shadow or
  half-luminance modes.
- VDP2: 704x448 interlaced (double density). Cell scroll screens NBG0 (16 colours), NBG1, NBG2 (NBG3
  in menus), and the rotation screen RBG0 with a coefficient table (the floor), rotation parameter
  mode 3. Sprite type 4, mixed RGB and palette. One window (WCTLB 0300). Fixed priorities (sprites 5
  and 6, NBG 1 to 7, RBG0 3 or 5). No colour calculation, no colour offset, no line or vertical cell
  scroll, no mosaic. (Colour offset is used after all: by the title screen and the opening movie.)

## The parts

- `renderer.{h,cpp}`: the renderer the hardware model drives. Its modes:
  - **GPU** (the default in a window; `--video gpu`): nothing is rasterised on the CPU but the VDP2's
    scroll screens. Each frame goes to a GPU backend as a `Frame` (`frame.h`).
  - **software** (the default headless; `--video software`): everything drawn here at the original
    resolution, pixel for pixel what the reference renderer (the hardware model's software renderer)
    gives. The reference draws nothing in this mode.
  - `SATRECOMP_VIDEO=check`: software, with the reference doing everything too, and every layer of
    every line and every frame compared. `=passthrough`: every call handed to the reference.
- `layers.cpp`: the VDP2's scroll screens a line at a time: NBG0-3 (cells or bitmap, scroll, zoom,
  line scroll, vertical cell scroll), RBG0 (both rotation parameter sets, coefficient tables per line or per dot, the
  screen-over modes), and the windows (two rectangles, line window tables, the sprite window, AND/OR).
- `renderer.cpp`, software: the sprite layer from the VDP1 framebuffer (the 16 sprite data formats,
  mixed RGB and palette, priorities, colour RAM, the sprite window) and the composition (highest
  priority shows; ties: sprites, RBG0, NBG0..NBG3; the back screen; sprite shadows; colour offset,
  which the game fades with).
- `raster.cpp`, software: the VDP1's commands rasterised into its framebuffer as the hardware does
  it (quads as lines between two edges, the extra pixel at each step of a slanted line, texture
  stepping with end codes and high speed shrink, Gouraud shading, the four colour calculation modes,
  mesh, MSB on, clipping, erase). The counters that step along edges, lines, textures and shading are
  in `counters.h`: satrecomp's own, counting by the hardware's rules as the reference does.
- `vdp1.cpp`: the VDP1's commands as quads for a GPU: sprites (normal, scaled, distorted), polygons,
  lines and polylines, with system and user clipping and local coordinates; framebuffer erases and
  swaps as events in order.
- `gpu.{h,cpp}`, `shaders/`: the SDL_GPU backend (Metal now; the shaders are generated as SPIR-V too,
  for Vulkan). `quad.frag` draws a quad's pixels into a target several times the original resolution
  that holds what the VDP1's framebuffer holds, a 16-bit value per pixel (and in a second channel, with
  mesh as transparency, a mesh quad's: docs/FEATURES.md, The Display page). It finds each pixel's place
  in the quad by the hardware's own rule (lines from edge A-D to edge B-C: a bilinear stretch) and
  picks the texel the hardware's stepping would (shrinking, stretching, high speed shrink).
  `compose.frag` reads that target as the VDP2 reads the framebuffer and puts it together with the
  VDP2's layers by priority, several samples a pixel where the target has more pixels than the screen.
  It also draws the rotation screen (the floor) itself, at the picture's resolution: the renderer
  gives it, per line of the original, where the line's first and last dots look in the map
  (`Renderer::FloorLine`), and the shader takes positions between the lines in between and reads
  pattern names, cells and colours from video memory. Lines it cannot do that way (a bitmap, RGB
  cells, per-dot coefficients or priorities, windows, both parameter sets) are drawn by the renderer
  into the layer's image as before; `SATRECOMP_FLOOR=image` does that for all of them.
  `tools/gen_shaders.py` (glslangValidator, spirv-cross) writes `shaders.inc`, which is committed.

## What is not done

Counted and reported at exit when a game asks for it.

- VDP2: mosaic, RBG1, framebuffer rotation. Lines are drawn without the effect.
- Colour calculation (transparency between layers) is done from what the manual says of it and from one
  game's use (Mega Man 8: scroll screens per character, by ratio and by adding; sprites by priority, added
  to the line colour screen), not checked against the reference yet. A pixel that asks for it is mixed with
  the one below it, or with the line colour screen's colour where the screen on top has that put in. Not
  done: a third screen mixed in (extended colour calculation, or the line colour screen mixed on with
  what is below it), blur (gradation), the colour calculation window; the ratios and the mode are a
  frame's on the GPU, not a line's. `--video-stats` counts the pixels that ask to be mixed (scroll screens
  with `--video gpu`, sprites with `--video software`).
- Vertical cell scroll (NBG0 and NBG1) is drawn from what the manual says of it and from one game's use
  (Mega Man 8's movies: a bitmap of 16.7 million colours, with line scroll, and two reads of the table
  per cell in the VRAM access cycle, whose table has the value in the second of every two entries). So:
  every read of the table in the cycle takes the next entry, and a screen with several keeps the last.
  Not checked against the reference or hardware: which cell a read late in the cycle is for, and a
  screen enabled with no read in the cycle (drawn without, and counted).
- GPU: the VDP1 drawing modes that read what is already in the framebuffer (shadow, half
  transparency, MSB on) draw as if replacing; end codes make a pixel transparent but do not cut the
  rest of the line; the game writing or reading the VDP1 framebuffer directly; the sprite window used
  as a window of other layers; 8-bit framebuffers.
- The VDP2's normal screens (NBG0-3) are drawn at the original resolution. Of an interlaced picture the GPU mode draws
  both fields' lines every frame (the normal screens' other lines half a line further on in their
  maps; the rotation screen's lines twice), so moving backgrounds are whole; `SATRECOMP_INTERLACE=1`
  gives a field per frame as the hardware does. Software mode keeps the other field's lines, as the
  original (and the reference) does.

## Checking

- `SATRECOMP_VIDEO=check`: the VDP1 framebuffer after every frame, every layer of every line and
  every picture against the reference. Fighting Vipers: nothing differs over 12,000 frames each of
  two movies (movies/native_71, native_74), and
  the state hashes (which cover the picture) are the same in software mode and passthrough.
- `SATRECOMP_GPU_CHECK=1 --headless --video gpu --internal-scale 1`: the GPU's VDP1 framebuffer
  against the reference rasteriser's, at the original resolution. They cannot be identical (the
  hardware draws slanted lines pixel by pixel, the GPU evaluates each pixel on its own); Fighting
  Vipers, 6,000 frames: of the pixels either drew, 60% identical, 12% within 2/31 per channel
  (shading rounding), 13% another texel, 15% drawn by only one of the two (edges).
  `SATRECOMP_GPU_DUMP=FRAME:PREFIX` writes both framebuffers of a frame.
- The floor drawn by the shader against the floor drawn by the renderer, both shown at the original
  size: 0.4% of pixels differ (the edges of the map's dots, which the shader places more finely).
- Headless GPU runs read the picture back, so `--shot-every N:PREFIX` works with `--video gpu`
  (`--output WxH` for the size). `tools/pngdiff.py DIR_A DIR_B [--field] [--sheet OUT.png]` compares
  two runs' screenshots.

## Widescreen

`--widescreen` (16:9; `--aspect W:H` for another shape; the launcher's "Widescreen" switch), with the GPU
renderer only. The picture keeps its height and shows more at both sides: for 16:9, 59 more of the VDP1's
pixels each side (470 instead of 352). A picture 320 across has wider pixels, so fewer of them make the same
margin: 54 each side (428 instead of 320; `Renderer::WideExtra`).

Nothing in the game had to change for the view itself. Its 3D code (the vertex transform at 0x0602331C and
the polygon list builders around 0x060230B4) culls by depth and facing only, not by the screen's left and
right edges, and leaves that to the VDP1's clipping; so the renderer widens the drawing area and everything
the game sends beyond the old edges simply shows:

- VDP1: every command is moved right by the extra columns; clipping at the hardware picture's left or right
  edge becomes clipping at the wider area's; an erase that covers the picture covers the wider one.
- Scroll screens: each line starts that much further left in its map and runs that much longer. Windows
  keep their place; beyond the picture's edges they are as at the edge.
- The floor (rotation screen): each line goes on at the same step beyond both ends, whether the GPU draws
  it from the map or it is drawn here dot by dot (a floor with one character repeated outside its map, say);
  a coefficient given for each dot stays beyond the ends as it is at them.
- A scene without the floor (menus, the opening movie, score tables) is not meant to be seen beyond the
  hardware's picture: it is shown as it is, with black at the sides. Unless the game says the frame is wide
  (`Game::wideScene`): a game of scroll screens and sprites alone, whose sources fill what the sides show
  (Mega Man 8 draws more columns of its stages' maps), is then shown beyond the edges like a scene with the
  floor.
- A polygon that goes across the whole of the hardware's picture (every corner at or beyond its left or right
  edge) goes across the wider one. Games clear part of the framebuffer this way where the erase does not reach
  in time (Mega Man 8: the erase takes the top 110 lines, a polygon of colour 0 the rest), and cover the
  picture with a colour.

A game that draws its 3D view with the VDP1 inside a user clipping rectangle a few dots in from the picture's
sides, a frame round the view (Shining the Holy Ark: 8 dots at each side), says how many dots in at most
(`Game::wideViewClip`). In widescreen such a rectangle is then widened as the picture is, keeping its distance
from the wide picture's sides, and a frame whose picture has the view is shown wide, as one with the floor is. A
VDP2 window with a side as close to the picture's side is the view's too (a sky shown only behind the 3D), and
is widened the same way.
The rest of the VDP1's work is clipped to the hardware's picture, as on the Saturn, unless it goes across the
whole of it (a cover of one colour, untextured or a few texels scaled up, that goes across it is stretched over
the wide picture, so that a game that clears the framebuffer so clears the sides too): the windows, the menus and the gauges stay in the middle 4:3, and what the game leaves beyond the
picture's edges for a 4:3 screen to hide (pieces of a window waiting to come in) is not seen.

Known limits: the gauges and timer stay where they are (in the middle 4:3); anything the game itself would
leave out because it is off the 4:3 picture would be missing at the sides (none seen so far); the software
renderer has no widescreen.

## In-between pictures

For a screen that shows more pictures a second than the game makes (`Renderer::SetBetween`, the port's
`smooth_motion` feature; GPU renderer only). Of each frame the backend makes one to three more pictures, each a
step of the way from the frame before to this one (`Frame::between`, `Gpu::Betweens`, `Gpu::Present(window, n)`).
Nothing is guessed from the pictures themselves: what has moved, and how far, is known.

- **Scroll screens** (NBG0 to NBG3): per row, by where the row starts in its map in the two frames
  (`Renderer::LayerMotion`; `Frame::layerMotion`). The frame before's picture of the screen has the last word: a
  game that keeps a small map and writes it one cell on every 8 or 16 dots, setting the scroll a cell back, shows
  a difference of 14 dots one way when the picture went 2 the other, so where the difference does not carry the
  old picture onto the new the movements a few cells either side are tried. Where none does (another picture),
  nothing has moved. An in-between picture shows the screen that much of its way back (`compose.frag`,
  `layerPixel`); what that takes from beyond the picture's edge comes from the frame before's picture. Rows
  drawn zoomed, and the rotation screen, are not moved.
- **The VDP1's work**: by a name the game's sources give (`satrecomp::MotionName`, `runtime/game.h`). The
  hardware reads nothing of a local coordinates command but its two coordinates, so its last two words can hold
  a mark and a name: what is drawn from that origin, until the next, is the thing of that name, and it has
  moved as its origin has since the command table before (the nth of a name there is the nth here; a thing
  only in the table before last, one drawn every other frame to flicker, half as far). Each in-between
  picture has a pair of framebuffers of its own that get every erase, swap and drawing the VDP1's pair gets,
  the quads that much of their motion back (`Quad::motion`). Things without a name stay where they are, so a
  game must name what moves with its backgrounds before it offers the feature (`Game::smoothMotion`).
- **Steady speeds** (`video/steady.h`). A game's places are whole dots, so a speed of a dot and a half a frame
  comes as steps of 1 and 2, and halving them gives a half, a half, one and one: finer, not even. But the last
  places of a thing say what steady speed it has, if it has one: any two of them bound it, and where the last
  few (up to 17) agree, the simplest fraction they allow is taken. The thing is then shown on the line of that
  speed that reaches its whole-dot places from behind: less than a dot from where the game has it, in the
  frame's own picture too (`Quad::offset`; the third pair of a row's floats in `Frame::layerMotion`), and going
  three quarters of a dot in every picture. This is done alike for each row of a scroll screen and for each
  named thing, so a thing that stands on a scrolling ground gets the ground's line (once it has been drawn a
  few frames). Where the places allow no steady speed (a start, a stop, a jump, a shake) everything is shown
  where the game has it. A game that scrolls by parts of a dot itself is left alone.
- A frame in which the VDP1 did not swap (the game took two frames over one) has no sprite movement to show;
  its in-between pictures move the scroll screens only.

Checking: `--shot-every N:PREFIX` writes a frame's in-between pictures beside it (`..._b1.png`, ...). At an
`--output` of 8 pixels a dot, a ground that scrolls a dot and a half a frame must be 6 pixels on in every
picture, in-between or not, and a sprite fixed to it must stay on it. `SATRECOMP_MOTION_LOG=1` says each frame
how far each scroll screen moved in whole dots and as shown, and how many quads are of no named thing (`=2`
lists them: what a game has still to name, if it moves with a background).

### Drawn by the game itself

A game whose picture is its 3D seen by a camera, made every other frame, can have its in-between pictures drawn
by itself instead (`Game::betweenRuns`, `runtime/game.h`; the port's `smooth_motion` for it is Off, 60 or 120 a
second (for a PAL game, game.cfg's `video = pal`, at the rate's ticks: `Port::SmoothTicksPerFrame`), and nothing above applies: `Frame::between` stays 0). Its 3D moves in perspective, so nothing of a
picture can be moved as a whole; but a picture depends on the camera alone, and the game's drawing is the
game's. So after a frame in which the VDP1 drew a new picture (`Machine::Vdp1Drawings`), the port runs the
frames that made it again from a copy of the machine taken before the frame the picture before was drawn in,
as far as the drawing and no further (`Machine::RunToDraw`), once for each picture wanted in between, with
`BetweenFraction()` saying how far: the game's sources put the camera that far from the picture before's
where the game makes its view, and what the VDP1 draws is that picture (`Renderer::TakeDrawing`: its quads and
the video memory they read). Then everything is put back as it was, as run-ahead puts it back
(`Port::BetweenRunsBefore`, `BetweenRunsAfter`).

- The frames run again see the controls they saw (while this is on, a frame's controls are those as it
  starts, and the last few are kept), and their own frame numbers (`FrameNumber()`): by the time a picture's
  frames run again the game has often begun the next, so the camera made in a run is matched with the one
  made in the same frame when it counted. They make no sound (`RunningAhead()` is true in them), the renderer
  draws nothing of the scroll screens in them (`Renderer::SetDrawingOnly`), and the GPU is given none of
  their frames.
- The GPU puts each drawing in the back framebuffer of a pair of its own as the next frame starts, which is
  before the swap that shows the new picture (`Gpu::SetGameDrawn`, `SetDrawings`); the pairs get the erases
  and swaps the VDP1's do. From that swap on, the nth picture shown (a frame's in-between pictures before its
  own) is the nth drawing, and after the last the VDP1's own picture: the new picture is seen a frame later
  than without, and everything else in the picture (the scroll screens, the colours) is the frame's own.
- The game says whether to make any (`Game::betweenRuns`, asked once a new picture: not where the camera has
  stood still, and not across a cut). Up to 7 a picture can be made, but each costs the frames that made the
  picture again, about two frames' work, so the port offers 60 and 120 a second.
- A game that does nothing toward a picture in the frame the picture before is drawn in that a copy of the
  machine taken after that frame does not hold can have the runs start a frame or more later
  (`Game::betweenRunsLater`), each run then a frame's work less. Its sources must then find the picture's
  things without seeing the picture begin, which may have been in a frame not run again.
- A game whose floor (the VDP2's rotation screen, drawn by the GPU line by line: `FloorLines`) changes with
  the swap that shows a new picture, and only then, can have it moved too (`Game::betweenFloor`): each
  in-between picture is composed with the floor's lines that far from the picture before's, where both are
  drawn by the GPU, and a line that is not is the frame's own (`Gpu::SetBetweenFloor`; `Drawing::fraction`).

Checking: `--shot-every` writes them beside the frames as above. A game can draw every picture with the camera
part of the way in its own frames (Shining the Holy Ark's `STHA_CAMERA_TEST`); each in-between picture must be
identical to that run's picture at the same fraction, and each frame's own picture to the run without. With
`--hash-log` and `SATRECOMP_HASH_NO_PICTURE=1` (the machine without the picture shown) the hashes of a run with
the feature and without must be the same: the runs again must leave nothing behind.

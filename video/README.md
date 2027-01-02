# CppDesk promo film

A 59-second film (3840 × 2160) with its own music. Every picture is path traced from 3D models that the scripts here build, and the music is played by recordings of real instruments. It is not part of the app, and nothing here ends up in a CppDesk download.

You need:

- Windows, [Blender 5.3](https://www.blender.org/download/) and an NVIDIA RTX graphics card. Set `BLENDER` to the program.
- [CuPy](https://cupy.dev/) in Blender's own Python, so that the graphics card also finishes the pictures: `<Blender>/5.3/python/bin/python.exe -m pip install "cupy-cuda12x[ctk]"`
- Node.js 22 or newer, [ffmpeg](https://ffmpeg.org/) and Edge or Chrome.
- A folder with about 30 GB free for the big files. Set `FILM_TOOLS` to it and put these in:
  - `inter/`: the font [Inter 4.1](https://github.com/rsms/inter/releases) (OFL), unpacked
  - `samples/vsco/` and `samples/vcsl/`: the instruments of [VSCO 2 CE](https://github.com/sgossner/VSCO-2-CE) and [VCSL](https://github.com/sgossner/VCSL) (both CC0)

Then run these in this folder, in this order:

```bash
node render.mjs screens                  # what the laptops show, from the pictures of the website
node render.mjs build                    # the fifteen shots, as .blend files
node render.mjs frames small 640 16 2    # a small version to check the movement (10 minutes)
node render.mjs frames full 3840 48 2    # the real one, 30 frames a second (about 7 hours on an RTX 3070 Laptop)
node render.mjs sound                    # the music
node render.mjs video full 3840 2 film.mp4
```

`frames` only makes the frames that are missing, so it can be stopped and started again. Run it once more with `1` instead of `2` for 60 frames a second.

The website hosts a smaller copy, and the main README links to it. After a change, make it again:

```bash
ffmpeg -hwaccel cuda -i film.mp4 -vf scale=1920:-2:flags=lanczos -c:v h264_nvenc -preset p7 -tune hq -multipass fullres -rc vbr -b:v 2100k -maxrate 8400k -bufsize 16800k -rc-lookahead 32 -bf 3 -b_ref_mode middle -spatial-aq 1 -temporal-aq 1 -pix_fmt yuv420p -c:a aac -b:a 192k -movflags +faststart ../site/film.mp4
```

- `film.py`: the shots. Each one is a function that builds its scene and returns `step(t)`, which sets everything for second `t`. To look at single moments: `blender -b -P film.py -- look out.png 960x540x32 wall:13.9,16 pal:43.6`.
- `kit.py`: what the shots are built from: the laptop, the letters, the logo, the floor, the lights and the camera.
- `screens.html` and `screens.mjs`: the moving pictures on the laptops.
- `grade.py`: turns the light of a frame into the final picture (glow, tones, grain, small print) and makes the video.
- `sound.py`: the notes, the sounds and the mix. Its times match `film.py`: 120 beats a minute, one beat is half a second. What the letters, lids and armour hit comes from the build step.

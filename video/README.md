# CppDesk promo film

A 38-second motion graphics film (1920 × 1080, 60 FPS) with its own music. It is not part of the app, and nothing here ends up in a CppDesk download.

You need Node.js 22 or newer, [ffmpeg](https://ffmpeg.org/) and Edge or Chrome. There are no packages to install. Run everything in this folder.

```bash
node sound.mjs            # make the music and the sounds: out/sound.wav
node render.mjs           # draw the film: out/cppdesk.mp4 (about 15 minutes)
node render.mjs 8.2 27.4  # draw only these moments, as pictures in out/
```

The website hosts a smaller copy, and the main README links to it. After a change, make it again:

```bash
ffmpeg -i out/cppdesk.mp4 -c:v libx264 -preset veryslow -crf 24 -c:a aac -b:a 160k -movflags +faststart ../site/film.mp4
node render.mjs 9.45
ffmpeg -i out/at-9.45.png -vf "scale=1280:-2:out_color_matrix=bt601:out_range=pc,format=yuvj420p" -q:v 3 ../site/film.jpg
```

To watch it while you work, open `index.html` in a browser. Click to start it with sound.

- `film.js`: all the movement. `render(t)` draws the picture at `t` seconds and remembers nothing, so every frame can be drawn on its own.
- `film.css` and `index.html`: the look. The fonts come from `fonts/` and `assets/`.
- `sound.mjs`: the music and sounds, worked out by the script itself. Its times match `film.js`: 120 beats a minute, one beat is half a second.
- `render.mjs`: takes the pictures with the browser and averages 8 or 16 of them into each frame for motion blur.

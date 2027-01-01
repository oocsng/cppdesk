# CppDesk promo video

The source of the 30-second CppDesk video (1920 × 1080, 60 FPS), made with [Remotion](https://www.remotion.dev/docs/the-fundamentals). It is not part of the app, and nothing here ends up in a CppDesk download.

You need Node.js. Run everything in this folder.

```console
npm ci                                   # install exactly what package-lock.json says
npm run dev                              # open the preview
npx remotion render CppDeskShowcase      # render the video into out/
npm run lint                             # check the code
```

## What is where

- `src/Root.tsx`: the whole video (`CppDeskShowcase`) and each scene by itself.
- `src/MainVideo.tsx`: the order of the scenes, the music and when each voice starts.
- `src/scenes/`: the five scenes. `src/theme.ts` and `src/Icons.tsx` hold the colours and icons.
- `public/audio/`: the music and the voices.
- `scripts/generate_bgm.js` makes the music on your PC. `scripts/generate_voiceover.js` makes the voices and sends their text to Microsoft's speech service for it.

The video shows CppDesk from before 1.3.0, so Deskpal is not in it.

## License

Some companies need a license to use Remotion: [read the terms](https://github.com/remotion-dev/remotion/blob/main/LICENSE.md).

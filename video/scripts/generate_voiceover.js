const { MsEdgeTTS, OUTPUT_FORMAT } = require("msedge-tts");
const fs = require("fs");
const path = require("path");

const clips = [
  {
    filename: "voice_scene1.mp3",
    text: "CppDesk. Remote desktop for Windows and Linux. Just connect.",
  },
  {
    filename: "voice_scene2.mp3",
    text: "Enter the nine-digit ID and the code, and you're in.",
  },
  {
    filename: "voice_scene3.mp3",
    text: "Up to sixty frames per second. Smooth and responsive, on every monitor.",
  },
  {
    filename: "voice_scene4.mp3",
    text: "Send files, open a terminal, hide the screen, and talk while you work.",
  },
  {
    filename: "voice_scene5.mp3",
    text: "Stuck? Ask Deskpal. It sees the screen, and points the way.",
  },
  {
    filename: "voice_scene6.mp3",
    text: "You are always in control. Free and open source. Get CppDesk today.",
  },
];

async function generateAll() {
  const tts = new MsEdgeTTS();
  // Using en-US-AvaNeural with subtle pitch reduction for a warm tone, at a pace that fits the scenes
  await tts.setMetadata("en-US-AvaNeural", OUTPUT_FORMAT.AUDIO_24KHZ_48KBITRATE_MONO_MP3);

  const outDir = path.join(__dirname, "..", "public", "audio");
  if (!fs.existsSync(outDir)) {
    fs.mkdirSync(outDir, { recursive: true });
  }

  for (const clip of clips) {
    const targetPath = path.join(outDir, clip.filename);
    console.log(`Generating ${clip.filename}...`);
    await new Promise((resolve, reject) => {
      const { audioStream } = tts.toStream(clip.text, {
        pitch: "-4Hz",
        rate: "+4%",
      });
      const out = fs.createWriteStream(targetPath);
      audioStream.pipe(out);
      out.on("finish", () => {
        const stat = fs.statSync(targetPath);
        const durationSec = (stat.size / 6000).toFixed(2);
        console.log(`Saved ${clip.filename} (${stat.size} bytes, ~${durationSec}s)`);
        resolve();
      });
      audioStream.on("error", reject);
      out.on("error", reject);
    });
  }

  console.log("All calm voiceover clips generated successfully!");
}

generateAll().catch((err) => {
  console.error("Error generating voiceovers:", err);
  process.exit(1);
});

import React from "react";
import { useVideoConfig, Easing, Audio, Sequence, staticFile } from "remotion";
import { TransitionSeries, linearTiming } from "@remotion/transitions";
import { fade } from "@remotion/transitions/fade";

import { Scene1Hero } from "./scenes/Scene1Hero";
import { Scene2Connect } from "./scenes/Scene2Connect";
import { Scene3Performance } from "./scenes/Scene3Performance";
import { Scene4PowerTools } from "./scenes/Scene4PowerTools";
import { Scene5Deskpal } from "./scenes/Scene5Deskpal";
import { Scene6Outro } from "./scenes/Scene6Outro";

export const MainVideo: React.FC = () => {
  const { fps } = useVideoConfig();

  // Total duration: 5 * 375 + 420 - (5 * 30) = 2145 frames (35.75 seconds at 60 FPS)
  return (
    <>
      {/* Background ambient music track */}
      <Audio src={staticFile("audio/bgm.wav")} volume={0.16} />

      {/* Voiceover Tracks (Strictly timed after transitions have settled, zero overlap) */}
      {/* Voiceover 1 (Scene 1: 0 - 375) */}
      <Sequence from={20} durationInFrames={335}>
        <Audio src={staticFile("audio/voice_scene1.mp3")} volume={1.0} />
      </Sequence>

      {/* Voiceover 2 (Scene 2: 375 - 720, starts after Transition 1 finishes) */}
      <Sequence from={385} durationInFrames={335}>
        <Audio src={staticFile("audio/voice_scene2.mp3")} volume={1.0} />
      </Sequence>

      {/* Voiceover 3 (Scene 3: 720 - 1065, starts after Transition 2 finishes) */}
      <Sequence from={730} durationInFrames={335}>
        <Audio src={staticFile("audio/voice_scene3.mp3")} volume={1.0} />
      </Sequence>

      {/* Voiceover 4 (Scene 4: 1065 - 1410, starts after Transition 3 finishes) */}
      <Sequence from={1075} durationInFrames={335}>
        <Audio src={staticFile("audio/voice_scene4.mp3")} volume={1.0} />
      </Sequence>

      {/* Voiceover 5 (Scene 5: 1410 - 1755, starts after Transition 4 finishes) */}
      <Sequence from={1420} durationInFrames={335}>
        <Audio src={staticFile("audio/voice_scene5.mp3")} volume={1.0} />
      </Sequence>

      {/* Voiceover 6 (Scene 6: 1755 - 2145, starts after Transition 5 finishes) */}
      <Sequence from={1770} durationInFrames={335}>
        <Audio src={staticFile("audio/voice_scene6.mp3")} volume={1.0} />
      </Sequence>

      <TransitionSeries>
        {/* Scene 1: Brand & Instant Standalone Value (0s - ~6.2s) */}
        <TransitionSeries.Sequence durationInFrames={375} premountFor={fps}>
          <Scene1Hero />
        </TransitionSeries.Sequence>

      <TransitionSeries.Transition
        presentation={fade()}
        timing={linearTiming({ durationInFrames: 30, easing: Easing.inOut(Easing.quad) })}
      />

      {/* Scene 2: Pairing & Direct Link (~6s - ~12.2s) */}
      <TransitionSeries.Sequence durationInFrames={375} premountFor={fps}>
        <Scene2Connect />
      </TransitionSeries.Sequence>

      <TransitionSeries.Transition
        presentation={fade()}
        timing={linearTiming({ durationInFrames: 30, easing: Easing.inOut(Easing.quad) })}
      />

      {/* Scene 3: Fluid Remote Desktop Experience (~12s - ~18.2s) */}
      <TransitionSeries.Sequence durationInFrames={375} premountFor={fps}>
        <Scene3Performance />
      </TransitionSeries.Sequence>

      <TransitionSeries.Transition
        presentation={fade()}
        timing={linearTiming({ durationInFrames: 30, easing: Easing.inOut(Easing.quad) })}
      />

      {/* Scene 4: Built-in Capabilities & Power Tools (~18s - ~24.2s) */}
      <TransitionSeries.Sequence durationInFrames={375} premountFor={fps}>
        <Scene4PowerTools />
      </TransitionSeries.Sequence>

      <TransitionSeries.Transition
        presentation={fade()}
        timing={linearTiming({ durationInFrames: 30, easing: Easing.inOut(Easing.quad) })}
      />

      {/* Scene 5: Deskpal (~23s - ~29.2s) */}
      <TransitionSeries.Sequence durationInFrames={375} premountFor={fps}>
        <Scene5Deskpal />
      </TransitionSeries.Sequence>

      <TransitionSeries.Transition
        presentation={fade()}
        timing={linearTiming({ durationInFrames: 30, easing: Easing.inOut(Easing.quad) })}
      />

      {/* Scene 6: Security Permissions & Outro CTA (~29s - 35.75s) */}
      <TransitionSeries.Sequence durationInFrames={420} premountFor={fps}>
        <Scene6Outro />
      </TransitionSeries.Sequence>
    </TransitionSeries>
    </>
  );
};

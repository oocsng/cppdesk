import React from "react";
import { Composition, Folder } from "remotion";
import { MainVideo } from "./MainVideo";
import { Scene1Hero } from "./scenes/Scene1Hero";
import { Scene2Connect } from "./scenes/Scene2Connect";
import { Scene3Performance } from "./scenes/Scene3Performance";
import { Scene4PowerTools } from "./scenes/Scene4PowerTools";
import { Scene5Deskpal } from "./scenes/Scene5Deskpal";
import { Scene6Outro } from "./scenes/Scene6Outro";

export const RemotionRoot: React.FC = () => {
  return (
    <>
      {/* Main 36-Second 60 FPS Showcase Video */}
      <Composition
        id="CppDeskShowcase"
        component={MainVideo}
        durationInFrames={2145}
        fps={60}
        width={1920}
        height={1080}
      />

      {/* Individual Scene Previews for Studio Timeline Editing */}
      <Folder name="Scenes">
        <Composition
          id="Scene1-Hero"
          component={Scene1Hero}
          durationInFrames={375}
          fps={60}
          width={1920}
          height={1080}
        />
        <Composition
          id="Scene2-Connect"
          component={Scene2Connect}
          durationInFrames={375}
          fps={60}
          width={1920}
          height={1080}
        />
        <Composition
          id="Scene3-Performance"
          component={Scene3Performance}
          durationInFrames={375}
          fps={60}
          width={1920}
          height={1080}
        />
        <Composition
          id="Scene4-PowerTools"
          component={Scene4PowerTools}
          durationInFrames={375}
          fps={60}
          width={1920}
          height={1080}
        />
        <Composition
          id="Scene5-Deskpal"
          component={Scene5Deskpal}
          durationInFrames={375}
          fps={60}
          width={1920}
          height={1080}
        />
        <Composition
          id="Scene6-Outro"
          component={Scene6Outro}
          durationInFrames={420}
          fps={60}
          width={1920}
          height={1080}
        />
      </Folder>
    </>
  );
};

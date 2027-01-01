import React from "react";
import { Easing, interpolate, useCurrentFrame } from "remotion";
import { THEME } from "../theme";
import { CheckIcon, MonitorIcon } from "../Icons";

const PointerIcon: React.FC<{ size: number }> = ({ size }) => (
  <svg width={size} height={size} viewBox="0 0 24 24">
    <path d="M3 3L21 10L13 13L10 21L3 3Z" fill={THEME.primary} stroke="#FFF" strokeWidth={1.5} strokeLinejoin="round" />
  </svg>
);

// Deskpal: a question about the other screen, the answer, and the pointer that shows the place
export const Scene5Deskpal: React.FC = () => {
  const frame = useCurrentFrame();
  const arrive = (start: number, length = 24) =>
    interpolate(frame, [start, start + length], [0, 1], {
      extrapolateLeft: "clamp",
      extrapolateRight: "clamp",
      easing: Easing.out(Easing.cubic),
    });
  const shown = (start: number, rise = 20): React.CSSProperties => ({
    opacity: arrive(start),
    transform: `translateY(${(1 - arrive(start)) * rise}px)`,
  });

  // The pointer leaves the panel and settles on the button
  const travel = interpolate(frame, [170, 215], [0, 1], {
    extrapolateLeft: "clamp",
    extrapolateRight: "clamp",
    easing: Easing.inOut(Easing.cubic),
  });
  const pointerX = interpolate(travel, [0, 1], [820, 484]);
  const pointerY = interpolate(travel, [0, 1], [250, 318]) - Math.sin(travel * Math.PI) * 50;

  return (
    <div
      style={{
        flex: 1,
        width: "100%",
        height: "100%",
        backgroundColor: THEME.bgMain,
        display: "flex",
        flexDirection: "column",
        alignItems: "center",
        justifyContent: "center",
        fontFamily: "'Segoe UI', -apple-system, BlinkMacSystemFont, sans-serif",
        position: "relative",
        overflow: "hidden",
      }}
    >
      <div
        style={{
          position: "absolute",
          top: "15%",
          left: "28%",
          width: 850,
          height: 850,
          borderRadius: "50%",
          background: `radial-gradient(circle, ${THEME.primaryGlow} 0%, rgba(250, 248, 245, 0) 70%)`,
          filter: "blur(60px)",
        }}
      />

      <div style={{ textAlign: "center", marginBottom: 36, zIndex: 1, ...shown(8) }}>
        <span style={{ fontSize: 14, fontWeight: 700, letterSpacing: "0.12em", color: THEME.primary, textTransform: "uppercase" }}>
          New: Deskpal, the Optional AI Helper
        </span>
        <h2 style={{ margin: "10px 0 0 0", fontSize: 54, fontWeight: 800, letterSpacing: "-0.03em", color: THEME.textPrimary }}>
          Stuck? Ask About the Screen.
        </h2>
      </div>

      <div
        style={{
          width: 1240,
          height: 500,
          display: "flex",
          position: "relative",
          backgroundColor: THEME.bgCard,
          borderRadius: 24,
          border: `1px solid ${THEME.border}`,
          boxShadow: THEME.shadowCard,
          overflow: "hidden",
          zIndex: 1,
          ...shown(22, 30),
        }}
      >
        {/* The other computer's screen */}
        <div style={{ width: 800, display: "flex", alignItems: "center", justifyContent: "center", background: "radial-gradient(circle at center, #35302B 0%, #1A1816 100%)" }}>
          <div style={{ width: 500, height: 220, boxSizing: "border-box", backgroundColor: "#FFF", borderRadius: 14, padding: 28, display: "flex", flexDirection: "column", justifyContent: "space-between" }}>
            <div>
              <div style={{ fontSize: 22, fontWeight: 700, color: THEME.textPrimary }}>The printer does not respond</div>
              <div style={{ marginTop: 10, fontSize: 17, lineHeight: 1.45, color: THEME.textSecondary }}>The Print Spooler service is not running.</div>
            </div>
            <div style={{ display: "flex", justifyContent: "flex-end", gap: 12, fontSize: 16, fontWeight: 600, color: THEME.textPrimary }}>
              <div style={{ padding: "11px 20px", borderRadius: 10, backgroundColor: THEME.bgSubtle, outline: `3px solid rgba(217, 119, 87, ${arrive(212, 12)})`, outlineOffset: 3 }}>Start the service</div>
              <div style={{ padding: "11px 20px", borderRadius: 10, backgroundColor: THEME.bgSubtle }}>Close</div>
            </div>
          </div>
        </div>

        {/* The panel */}
        <div style={{ flex: 1, padding: 26, display: "flex", flexDirection: "column", borderLeft: `1px solid ${THEME.border}`, fontSize: 17, lineHeight: 1.45, color: THEME.textPrimary }}>
          <div style={{ display: "flex", alignItems: "center", gap: 10, fontSize: 20, fontWeight: 700 }}>
            <PointerIcon size={24} />
            Deskpal
          </div>
          <div style={{ marginTop: 22, alignSelf: "flex-end", display: "flex", alignItems: "center", gap: 6, fontSize: 14, color: THEME.textSecondary, ...shown(55) }}>
            <MonitorIcon size={14} color={THEME.textSecondary} />
            Office&apos;s screen
          </div>
          <div style={{ marginTop: 6, alignSelf: "flex-end", padding: "11px 16px", borderRadius: 16, backgroundColor: THEME.bgSubtle, ...shown(55) }}>What does this message mean?</div>
          <div style={{ marginTop: 22, ...shown(110) }}>
            The service that passes documents to the printer has stopped. Choose <b>Start the service</b>, then print again.
          </div>
          <div style={{ marginTop: 12, fontSize: 14, color: THEME.textSecondary, ...shown(135) }}>AI answers can be wrong. Check before you act.</div>
          <div style={{ marginTop: "auto", padding: "14px 16px", borderRadius: 14, border: `1.5px solid ${THEME.primary}`, color: THEME.textSecondary }}>Reply</div>
        </div>

        {/* Seen on this side only */}
        <div style={{ position: "absolute", left: pointerX, top: pointerY, opacity: arrive(165, 10), display: "flex", alignItems: "flex-start" }}>
          <PointerIcon size={34} />
          <span style={{ marginTop: 26, padding: "5px 12px", borderRadius: 8, backgroundColor: THEME.primaryHover, color: "#FFF", fontSize: 16, fontWeight: 600, opacity: arrive(212, 12) }}>Choose this</span>
        </div>
      </div>

      <div style={{ marginTop: 32, display: "flex", gap: 32, zIndex: 1, ...shown(190, 15) }}>
        {["Your own OpenAI or Claude API key", "You see what is sent, and can hide parts", "It only points. You click."].map((text) => (
          <div key={text} style={{ display: "flex", alignItems: "center", gap: 8, fontSize: 18, fontWeight: 600, color: THEME.textSecondary }}>
            <CheckIcon size={16} color={THEME.success} strokeWidth={2.5} />
            {text}
          </div>
        ))}
      </div>
    </div>
  );
};

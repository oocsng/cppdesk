# Mac host: what to check on a real Mac

CI can build the Mac app and test its logic, but hosted machines cannot grant Screen Recording or Accessibility, so
these need a person on a Mac. Use the `CppDesk-mac-untested` artifact (see the README) and a second machine (Windows,
Linux or another Mac) as the viewer. Note the macOS version and whether the Mac is a laptop or a desktop.

## Permissions
- [ ] First launch: the dashboard shows "Allow screen sharing" with two rows.
- [ ] "Allow..." for Screen Recording opens the right System Settings page; after turning it on and coming back, the card offers "Restart CppDesk"; after the restart the Screen Recording row is gone.
- [ ] "Allow..." for Accessibility shows macOS's own prompt, and the row disappears within a second of turning it on (no restart needed).
- [ ] Settings -> System & Service lists both permissions with the right state.
- [ ] A connection request while a permission is off shows the warning line before Accept.

## Seeing the screen
- [ ] The viewer sees the Mac desktop, sharp, at the right size and aspect (also on a Retina laptop screen).
- [ ] Moving a window, scrolling and playing a video look smooth; note the frame rate on the viewer.
- [ ] With Very high chosen on the viewer, dragging a window without stopping gives close to 60 FPS; with Balanced about 30.
- [ ] Two displays: switching the monitor on the viewer shows the other display, with clicks landing correctly.
- [ ] Putting the Mac to sleep and waking it, or locking and unlocking, brings the picture back (or ends the session cleanly).
- [ ] Turning Screen Recording off in System Settings during a session ends the picture and the card comes back.

## Controlling the Mac
- [ ] Mouse moves and clicks land exactly where the viewer points (compare on a Retina screen and on a second display).
- [ ] Dragging a window or selecting text works (real drag, not a series of clicks); double click opens a file, triple click selects a line.
- [ ] Right click opens the context menu; the scroll wheel scrolls in both directions.
- [ ] Typing letters, digits, symbols and Return/Delete/Tab/Escape works.
- [ ] From a Windows viewer: Ctrl+C / Ctrl+V / Ctrl+A act as Command+C / V / A on the Mac; the Windows key acts as Control.
- [ ] Ending the session while holding a key or button leaves nothing stuck on the Mac.

## Sound
- [ ] Voice intercom: the first use asks for the microphone; after allowing it, the viewer hears the Mac's room and the Mac hears the viewer, clearly and without echo piling up.
- [ ] While the viewer talks, the dashboard's session box says "Microphone is on. The other person can hear this room."; it disappears when the viewer stops or the session ends (also when the connection is cut).
- [ ] On macOS 13 or later: sound played on the Mac (music, a video) is heard on the viewer; CppDesk's own sounds and the viewer's voice are not sent back to the viewer.
- [ ] On macOS 12: the picture works as before and there is simply no host sound.
- [ ] The viewer's volume slider and mute button act at once; a viewer that starts muted hears nothing until it unmutes.
- [ ] Pausing the viewer's network for a few seconds and resuming does not leave the sound seconds behind.

## Deskpal (on the Mac as viewer)
Needs an OpenAI or Claude API key, which costs a little at its maker.- [ ] Settings > Deskpal: **Test and save** accepts a good key and says what is wrong with a bad one.
- [ ] In a session, the small picture in the message box follows the other screen, and a question about it gets a fitting answer.
- [ ] A part you hide is grey in the picture that goes along.
- [ ] The pointer lands on the right place, also on a Retina screen, and the other computer does not see it.
- [ ] The microphone beside Send starts Apple's dictation, and the words land in the message box.
- [ ] Opening the panel makes the window wider to the right; closing it goes back the same way.
- [ ] After CppDesk was closed and opened again, it asks for the key again (on a Mac it is kept in memory only).
- [ ] **Continue with ChatGPT** (needs a Plus or Pro plan): sign in, ask a question, sign out.
- [ ] **Run AI assistant on this PC** (needs Claude Code): **Check** works, and a question gets an answer.

## Report
Send the macOS version, hardware, what failed and, if the app crashed, the crash report from Console.app.

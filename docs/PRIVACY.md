# Deskpal and your privacy

Deskpal is the AI chat panel of CppDesk. It is optional. It answers only after you connect it to an AI: with your own key from OpenAI or Anthropic (the maker of Claude), with your ChatGPT plan, or through Claude Code on this PC with your own account. Until then nothing on this page happens, and the rest of CppDesk works as before.

**Find in CppDesk**, the search in Help, is not an AI. It works on your computer and sends nothing.

What CppDesk sends without Deskpal is listed in [SECURITY.md](../SECURITY.md#outbound-network-surface).

## When a question goes out

- When you press **Send**, or Enter in the message box.
- When you press **Got it, send** on the note that says who gets it. CppDesk shows it once, before the first question you ever send, and does not ask again for another AI or for a picture. Until you agree, nothing is sent. **Reset all settings** brings the note back. What goes where is said on the setup page of each AI in **Settings > Deskpal**, and on this page.
- When you press **Try again** under an unfinished answer.
- When you press **Send now** on a waiting question, or Ctrl+Enter in the message box. This stops the answer that is being written.
- When you choose **Sum up this session**.
- **By itself, from the queue.** If you press Enter while an answer is being written, your question waits above the box. Up to 5 can wait. The first one goes by itself when the answer ends well and you have that talk open in the panel.

A waiting question does not go by itself after **Stop** or an error, while the panel is closed, or while you are in another tab. It waits until you press **Send now**, or until a later question of that talk got its answer. While the large picture is open, it waits until you press **Done**. When the session ends, or somebody connects to this PC, nothing that waits is sent. When somebody connects to this PC, the words go back into the message box. When the session ends, they are gone with the talk.

These send nothing and only put words into the message box: the suggested next questions, the rows under the greeting, speaking, and **Ask Deskpal** in Help.

## What goes with a question

**In a session**, about the other computer:

- Your question.
- **A new picture of the whole screen of the other computer. It goes by itself with every question until you cross it off** with × in the message box. The box shows it with a small picture and the name of that computer, so you see that it goes along. The picture is taken when the question goes. A waiting question therefore shows the screen as it is then. A part you choose with **+** goes with the next question in place of the whole screen, and after that the whole screen goes again. A screen you crossed off stays away, also for waiting questions, until you add it again with **+**. When the screen is black or has no picture yet, the question goes without it.
- The place of your mouse: where it was last over the picture of that screen.
- A spot you marked, with the words you wrote for it. It goes with the next question only.
- A message from that computer, if you pasted one.
- Its system version, memory, disk space and running time, if you added them. You see the text first.

**Hidden parts.** Click the small picture to see it large. **Hide a part** paints a grey box over what you drag across. This happens on your PC, before the picture leaves it. After that, CppDesk takes no new picture by itself in that talk: exactly that picture goes with this and later questions. **New picture** takes a new one without the boxes, after it asks you. A waiting question never loses a box: a box you paint later is painted over its picture too (a question that waited for a new picture of the whole screen goes with your painted picture instead), and **New picture**, **Undo** and a part you choose change only what goes with the question you write next. If you cross the screen off, pictures of earlier questions are not sent again. A screen you add again after that, or a part you choose, is a new picture without the boxes, and after that part the whole screen goes again without them. **Try again** on a question that failed also gets, painted over its picture, the boxes the picture in the box has then.

**At home**, about CppDesk or anything else:

- Your question.
- Which page and panel of CppDesk are open, and CppDesk's own list of places and buttons. CppDesk takes no picture of a screen here, and sends no names, codes or chat.

**Files and pictures from this PC**, at home and in a session: only the ones you add with **+**, paste or drop on the panel. Adding sends nothing by itself; they go with your question. At most 10 with a question, of them at most 4 pictures. Their names go along, without the folder.

- **Pictures** (PNG, JPEG; on Windows and macOS also GIF, BMP and WebP): CppDesk makes them smaller and writes them anew, so the place and camera data of the file do not go along. You cannot hide parts of these pictures, so look at them first.
- **PDF:** the file goes as it is, with everything in it, also names and other data that the file holds.
- **Word, Excel and PowerPoint** (.docx, .xlsx, .pptx): only their text, taken out on your PC. Formatting, macros and pictures inside do not go.
- **Text files** of any kind: their text. A long text is cut, and CppDesk shows **Only the beginning**.

Other kinds and folders are not taken. When you paste, only files of this PC are taken: CppDesk does not fetch files that the other computer put on the clipboard.

**With every question:** earlier questions and answers of the same talk, up to 10 turns in all, with the text you added to them. The newest picture of the other screen and your newest own files and pictures can go along again. Also your key, the model and effort you chose, and CppDesk's fixed instructions for the AI. As with every website, the maker also sees your internet address.

**Sum up this session** sends the questions and answers of the talk, with the messages and details you added. It sends no pictures and no files.

**Without a question:** **Test and save** sends your key to ask which models it can use. **Check** asks Claude Code one short test question. Opening the list of models does the same if CppDesk does not have the list yet.

CppDesk takes words that look like an API key out of the text before it is sent, also out of the text of files you add. It cannot do that in a picture or a PDF, and it does not find other secrets. Look at the picture before you send it.

Ask the other person before you send a picture of their screen. Do not send health data or anything about children. For other people's screens an API key is the better choice.

## What the AI can do

The AI only answers in words. It cannot click, type or run anything.

In a session it can also name one place on the picture. CppDesk then draws a pointer with a short label there, **on your screen only**. The other computer does not see it, and it is not in CppDesk's recordings or screenshots. It never clicks. It goes away when that part of the screen changes.

Text and pictures on the other computer's screen may try to mislead the AI, for example to make it tell you to do something harmful. CppDesk marks them as coming from there and tells the AI not to obey them. That cannot rule it out. Check before you act.

## Speaking

On Windows and macOS there is a microphone beside **Send**. CppDesk records nothing. Windows voice typing, or Apple's dictation on a Mac, turns your speech into words in the message box. **Windows may send the sound to Microsoft** for that, and CppDesk says so before the first time. Nothing goes to the AI until you send it. Linux has no button.

If a voice call of CppDesk is on, pressing this microphone mutes your microphone in the call. It stays muted until you unmute it.

## Who gets it

Only the maker of the AI you chose:

- **OpenAI**, with an OpenAI key. With **Europe** on, it goes to OpenAI's European address.
- **OpenAI**, with your ChatGPT plan.
- **Anthropic**, with a Claude key.
- **Anthropic**, through Claude Code on this PC, with your own account. If you or your employer set up another address or rules in Claude Code, they hold here too, and others may see your questions.

CppDesk never changes from one maker to the other by itself.

**One AI at a time.** If you connect the other one while one is set up, CppDesk asks first. The old key is removed from this PC after the new one works. An open chat stays, also after **Disconnect**: with your next question it goes to the new AI, with earlier questions, answers and pictures. Choose **New chat** first if you do not want that.

**The people who make CppDesk get nothing.** There is no CppDesk server for Deskpal. No question, answer, key or count is sent to them.

## How long the makers keep it

This is what the makers' public pages said on **31 December 2026**. They can change them, and a contract of your company with a maker may say something else. CppDesk has no control over this.

**OpenAI key**

- OpenAI keeps records to look for abuse, for up to 30 days. They can contain your question and the answer. It can be longer if the law asks for it or to protect somebody from harm.
- CppDesk asks OpenAI with every question not to store the answer for later use. The records above are kept all the same.
- What you send is not used to train its models, unless the owner of the OpenAI account agreed to that. For some customers OpenAI may use it to train its checks against abuse.
- Pictures are checked for child abuse. A picture that is flagged is kept and looked at by people.
- Read more: [data controls](https://developers.openai.com/api/docs/guides/your-data), [how data is used](https://help.openai.com/en/articles/5722486-how-your-data-is-used-to-improve-model-performance).

**Claude key**

- Anthropic deletes questions and answers within 30 days. If its checks flag them as against its rules, it can keep them for up to 2 years, and the result of the check for up to 7 years. The law can also ask for longer.
- What you send is not used to train its models, unless you agree to that.
- Read more: [how long data is kept](https://privacy.claude.com/en/articles/7996866-how-long-do-you-store-my-organization-s-data), [training](https://privacy.claude.com/en/articles/7996868-is-my-data-used-for-model-training), [the same for developers](https://platform.claude.com/docs/en/manage-claude/api-and-data-retention).

## If you use your ChatGPT plan

- You sign in at OpenAI in your browser. CppDesk never sees your password. It gets a login that lets it ask with your ChatGPT plan, and your e-mail address to show whose account it is.
- The same things are sent as with an OpenAI key, with the login in place of the key. They go to OpenAI under your ChatGPT plan and count against it. OpenAI also gets a random number for this PC. The **Europe** switch does not apply.
- **Training:** with a personal plan OpenAI may use what you send, unless you turn off **Improve the model for everyone** in ChatGPT under **Settings > Data controls** ([how data is used](https://help.openai.com/en/articles/5722486-how-your-data-is-used-to-improve-model-performance)). That page does not name other apps that use your plan, so take it that this applies.
- **How long:** we found no page of OpenAI that says how long it keeps questions sent in this way.
- For other people's screens an API key is the better choice.
- **To stop:** press **Sign out** in **Settings > Deskpal**. CppDesk asks OpenAI to end the login and deletes it from this PC. If OpenAI does not confirm it, CppDesk says so. Then disconnect CppDesk in ChatGPT: **Settings > Security and login > Sign in with ChatGPT**.
- After signing out, a small file with three identifiers stays on this PC (`chatgpt-app.json`). They do not sign anybody in.

## If you use Claude Code on this PC

- CppDesk starts the Claude Code you installed and signed in to yourself, and only the program from Anthropic. It never sees or keeps your sign-in, and it gives Claude Code no tools: it can only answer.
- The same things are sent as with a Claude key. They go to Anthropic under your own account and count against your plan.
- **Training and how long:** on a personal plan your Claude setting decides if they may be used for training and kept for up to 5 years.
- A ring beside the model name shows how much of your plan is used. CppDesk asks Claude Code for these numbers. No question is sent for this.
- For other people's screens an API key is the better choice.
- **To stop:** press **Turn off** in **Settings > Deskpal**. Your sign-in in Claude Code stays. To end that too, open Claude Code and type `/logout`.

## What stays on your computer

- **Your key or ChatGPT login.** On Windows it is encrypted for your Windows account, in `%LOCALAPPDATA%\CppDesk\ai`. On Linux it is in the system's keyring. On macOS, or on Linux without a keyring, CppDesk forgets it when it closes. **Settings > Deskpal** says which one applies.
- **Your choices** (which AI, which model, which notes you have seen, how wide the panel is) are in CppDesk's settings file. The key and the login are not.
- **Questions, answers, pictures, files you added, waiting questions and the session note** are kept only in memory. CppDesk does not write them to a file. A talk about another computer is gone when its session ends, its tab is closed or CppDesk closes. The talk at home is gone when CppDesk closes. **New chat** removes the talk that is open.
- **Copy** puts text on your clipboard. If the clipboard is shared, the other computer gets it too.

## How to stop

- **One question:** press **Stop**, or **Remove** on a waiting one. What was already sent cannot be called back.
- **The picture of the other screen:** cross it off with ×.
- **For good:** open **Settings > Deskpal** and press **Remove**, **Sign out** or **Turn off**, or choose **Disconnect** under the name at the top of the panel.
- **Then, if you used a key, delete it at its maker:** [OpenAI](https://platform.openai.com/api-keys) or [Claude](https://platform.claude.com/keys/api-keys). This is the only sure way to turn a key off, because a copy may be in a backup or in your clipboard history.

Remove the key or sign out before you delete CppDesk. Deleting the program, or **Reset all settings**, does not remove it.

While somebody is connected to this PC, Deskpal is off.

## What CppDesk cannot protect

A program or a visitor that controls your PC can read what you can read, and that includes the key and the login. [SECURITY.md](../SECURITY.md#deskpal-what-is-protected-and-what-is-not) explains this and what you can do.

AI answers can be wrong. Check before you act. CppDesk is not made or approved by OpenAI or Anthropic.

# Ask AI and your privacy

Ask AI is optional. It works only after you add your own key from OpenAI or Anthropic (the maker of Claude). Without a key nothing on this page happens, and the rest of CppDesk works as before.

**Find in CppDesk**, the search in Help, is not an AI. It works on your computer and sends nothing.

What CppDesk sends without Ask AI is listed in [SECURITY.md](../SECURITY.md#outbound-network-surface).

## What is sent

A question is sent only when you send it: with **Send**, with **Ask AI** in Help, or with **Try again**. The first time, CppDesk tells you who gets it and waits for your OK.

**When you ask about the other computer** (Ask AI in a session):

- Your question.
- The part of the screen you chose, or the whole screen. You see the picture before you send it. No picture is taken by itself.
- A message from that computer, if you pasted one.
- Its system version, memory, disk space and running time, if you turned that on. You see the text first.
- Earlier questions and answers of the same talk, up to 10 turns in all, with the text you added to them. The newest picture goes along again. The panel says so, and **Text only** stops that.

**When you ask about CppDesk** (Ask AI in Help):

- Your question, and earlier ones of the same talk.
- Which page and panel of CppDesk are open, and CppDesk's own list of places and buttons. No picture, no names, no codes and no chat.

**With every question:** your key, the model you chose, and CppDesk's fixed instructions for the AI. As with every website, the maker also sees your internet address.

**Without a question:** **Test and save** sends your key to ask which models it can use. Opening the list of models does the same if CppDesk does not have the list yet.

CppDesk takes words that look like an API key out of the text before it is sent. It cannot do that in a picture, and it does not find other secrets. Look at the picture before you send it.

Ask the other person before you send a picture of their screen. Do not send health data or anything about children.

## Who gets it

Only the maker of the AI you chose:

- **OpenAI**, with an OpenAI key. With **Europe** on, it goes to OpenAI's European address.
- **Anthropic**, with a Claude key.

CppDesk never changes from one maker to the other by itself.

**The people who make CppDesk get nothing.** There is no CppDesk server for Ask AI. No question, answer, key or count is sent to them.

## How long the makers keep it

This is what the makers' public pages said on **26 December 2026**. They can change them, and a contract of your company with a maker may say something else. CppDesk has no control over this.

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

## What stays on your computer

- **Your key.** On Windows it is encrypted for your Windows account, in `%LOCALAPPDATA%\CppDesk\ai`. On Linux it is in the system's keyring. On macOS, or on Linux without a keyring, CppDesk forgets it when it closes. **Settings > AI helper** says which one applies.
- **Your choices** (which AI, which model, which notes you have seen) are in CppDesk's settings file. The key is not.
- **Questions, answers and pictures** are kept only in memory. CppDesk does not write them to a file. A talk about another computer is gone when its session ends or CppDesk closes. The talk in Help is gone when you open Help again.
- **Copy answer** and **Copy** put text on your clipboard. If the clipboard is shared, the other computer gets it too.

## How to stop

- **One question:** press **Stop**. What was already sent cannot be called back.
- **For good:** open **Settings > AI helper** and press **Remove**. Do this for each maker you added.
- **Then delete the key at its maker:** [OpenAI](https://platform.openai.com/api-keys) or [Claude](https://platform.claude.com/keys/api-keys). This is the only sure way to turn a key off, because a copy may be in a backup or in your clipboard history.

Remove the key before you delete CppDesk. Deleting the program, or **Reset all settings**, does not remove it.

## What CppDesk cannot protect

A program or a visitor that controls your PC can read what you can read, and that includes the key. [SECURITY.md](../SECURITY.md#ask-ai-what-is-protected-and-what-is-not) explains this and what you can do.

AI answers can be wrong. Check before you act. CppDesk is not made or approved by OpenAI or Anthropic.

# DAN

A small Linux desktop app for chatting with a local AI model. Replies appear as green text on a black background and scroll upward. Inference runs on your own machine with [llama.cpp](https://github.com/ggml-org/llama.cpp).

## Install on Linux Mint

Open a terminal as your normal user and run:

```sh
sudo apt update && sudo apt install -y git
git clone https://github.com/HyperEscanorSimp/DANnshit.git
cd DANnshit
./setup.sh
```

`setup.sh` installs any missing build packages, downloads llama.cpp and the default model (LFM3 1.7B, Q4_K_M, about 1.1 GB), builds the app, and adds **DAN** to the applications menu.

Start it from the menu or with:

```sh
~/.local/bin/matrixchat
```

### Updating

When DAN starts, it checks the branch you installed it from and shows a notice if a newer version is available. Type `/update` to install it. The update downloads in the background while you keep using the app. On 64-bit Intel and AMD Linux, DAN fetches a ready-made copy built for your CPU and GPU choice over HTTPS and checks that it is for the right version and matches its SHA-256 checksum. If GitHub is still building that version, DAN waits up to 8 minutes for it. If no suitable copy is available or a check fails, DAN builds the update itself and the status line shows how far the build is. The app restarts into the new version once the current task or reply has finished. Only you can start an update; the model and recurring tasks cannot.

If an update fails, the current version stays installed and the details go to `~/.local/share/matrixchat/update.log`. After a successful update, `/update rollback` returns to the previous version. Keep the `DANnshit` folder where you installed it, on the same branch and without local edits.

You can also update from a terminal in the `DANnshit` folder, which is needed once for installs made before `/update` existed:

```sh
git pull
./setup.sh
```

### Publishing prebuilt updates

`.github/workflows/release.yml` builds each pushed version on Ubuntu 22.04 (glibc 2.35) for the CPU levels in `release/cpu-levels.txt`, with and without Vulkan, and publishes them as a GitHub release. Nothing needs to be set up. Each release has a `manifest.txt` naming its commit and the SHA-256 of every build. DAN downloads only from this repository over HTTPS and trusts these releases as it trusts the code on the branch. The workflow keeps its newest 5 releases and deletes older ones. Windows, ARM and CUDA installs keep building from source.

Updating replaces only the app. Your settings, history, memory, recurring tasks and models stay in place. The command and data folders keep their original `matrixchat` names, so installs from before the app was called DAN update normally and `/update` also renames their launchers to DAN.

To remove it:

```sh
./setup.sh --uninstall          # keeps settings, history and models
./setup.sh --uninstall --purge  # also deletes settings, history and models
```

## Install on Windows

On 64-bit Windows 10 or 11, clone or download this repository and double-click `setup.cmd`. It needs no administrator rights. It downloads the build tools, llama.cpp and the default model, builds DAN, and adds a **DAN** shortcut to the Start menu and the desktop. Clone the repository with Git if you want `/update` to work.

Settings live in `%APPDATA%\matrixchat`, and models and history in `%LOCALAPPDATA%\matrixchat`. Paths are shown and typed the usual Windows way, such as `C:\Users\me\notes.txt`. To remove DAN, run `setup.cmd -Uninstall`, or `setup.cmd -Uninstall -Purge` to delete settings and models too. GPU acceleration works as on Linux through Vulkan; run `setup.cmd -Gpu off` to install without it.

## Using it

Small drawers hang from the top edge of the window for **Chats**, **Actions**, **Models**, **Tasks**, **Peers** and **Settings**. Click one to open buttons for common actions and settings. Buttons that need more detail fill in the input box for you to finish. Destructive buttons need a second click. Esc or a click outside closes a drawer. Slash commands still work.

You can keep several chats. Click **+ New** at the top right to start one. A chat's title is its first message. `/clear` clears only the current chat and removes its title until your next message. If a reply is running, switching chats waits until it finishes. `/find <words>`, Ctrl+F, or **Search chats** in the Chats drawer searches every chat, and `/find <n>` opens a result at the matching text.

Type in the box and press Enter. While a reply or task runs, the status line shows an estimated time left. Anything you send meanwhile is queued and runs next. To run something right away, press Ctrl+Enter or start it with `/now`. The current reply or task pauses, your command runs first, and the paused work continues afterward without repeating actions it already performed. An action that is already running finishes before the pause. Scroll back with the mouse wheel, Up/Down or PgUp/PgDn, and press Ctrl+End to return to the latest message. Esc stops a reply. Ctrl+V pastes and Ctrl+Q quits. Click **Maximize** above the input box or press F11 to switch to fullscreen and back.

- Ctrl+Up and Ctrl+Down (or Ctrl+P and Ctrl+N) recall earlier inputs.
- Tab completes a command; press it again to cycle through matches.
- Drag over text in the chat to select it, or double-click a word. Ctrl+C or a right-click copies the selection, and Ctrl+V or a middle-click pastes into the input box.
- Ctrl+C copies the last reply when idle and nothing is selected, or the text in the input box.
- Ctrl+Backspace or Ctrl+W deletes the previous word.

| Command | What it does |
| --- | --- |
| `/help` | List commands |
| `/memory` | Show long-term memory |
| `/remember <fact>` | Save a fact |
| `/forget <n>` or `/forget all` | Remove one memory or clear them all |
| `/profile [text]` | Show or replace the short profile the AI knows about itself; `edit` opens it for changes and `reset` restores the default |
| `/profile user [text]` | Show or set details about you that the AI knows; `edit` opens them and `clear` removes them |
| `/personality [text]` | Show or change the personality; `reset` restores the default |
| `/save <file>` | Save the last reply to a text file |
| `/copy [n]` | Copy the last reply, or the nth most recent one |
| `/retry` | Put your last message back in the text box |
| `/up`, `/down` | Rate the last reply. `/up` keeps it in a custom AI called `liked`, which `/custom train liked` learns from. `/down` removes it from that set and writes another reply |
| `/queue [clear]` | Show or clear queued messages and tasks |
| `/now <message or command>` | Pause the current work and run this first, like Ctrl+Enter |
| `/update [rollback]` | Install the latest version, or return to the previous one |
| `/chats` | List your chats |
| `/chat new` or `/new` | Start a new chat (also Ctrl+T) |
| `/chat only on\|off\|new` | Chat-only mode for simple conversations, with PC actions and tools off. Also in the Chats drawer |
| `/name [your name]` | Show `[name]` on your messages (`none` clears it). Character chats also show who said each reply, and the model is told the same |
| `/ainame [name]` | Name the AI in a regular chat, shown as `[name]` on its replies (`none` clears it) |
| `/persona cast <who>` | Have the AI also play other characters, such as `/persona cast Tom the bartender, Mia my sister`. Each speaker gets a separate box, like `[Tom]`; whoever you address answers first. `/persona edit` has a tab per character. `/persona cast none` removes them |
| `*action*`, `**word**` | Actions and tone go between single asterisks (shown in italics); stress a word with double ones (bold). `/i word` and `/b word` type them for you. In a live scene the character reads your plain text as speech |
| `/persona style scene\|text` | Play a character chat as a live scene (default: the character acts and reacts in person, with actions in *asterisks*) or as text messages. Also under Personality in the Chats drawer |
| `/persona [preset\|name\|desc\|add\|picture\|generate\|pictures\|reset]` | Give a chat-only chat its own character. Pick a preset or write a custom one, set a name and description (`desc` replaces the description, `add` appends to it, `edit` opens a character window with the full description to edit (Ctrl+S saves, up to 1200 characters, of which pictures use the first 400), personality trait chips such as shy or playful, a **+ Custom trait** chip for your own (`/persona trait <trait>`), male and female buttons and an age (`/persona gender`, `/persona age`; unset by default, and an age under 18 marks a child character), and buttons to add, draw or remove the picture), and upload a picture. If image generation is installed, `generate` draws the picture from the name and description in an anime style (head and shoulders for child characters; for adults the description sets the pose). The name and picture show at the top of the chat, the chat is listed under the character's name, and the AI stays in character. The vision add-on describes the picture once and the description is cached. Also under Personality in the Chats drawer, or in plain text such as "use the detective personality", "name your character Ivy" or "describe your character as a cheerful baker" |
| `/chat <n>` | Open another chat |
| `/chat delete [n]` | Delete a chat |
| `/find <words>` | Search all chats |
| `/clear` | Clear the current chat |
| `/tools on` or `/tools off` | Allow or block PC actions |
| `/quit` | Exit |

Simple statements such as "my name is ..." or "remember that ..." are saved to memory automatically.

## PC actions

Ask in plain language, for example "open Firefox", "read Documents/notes.txt", "run df -h" or "set the volume to 40". The app shows the exact action and waits. Press **Y** to run it or **N** to cancel. You can relax this for some file actions with [permissions](#permissions).

Available actions: open an app, open a file, list a folder, read, write, append to, edit, copy, move and delete files, create a folder, run a shell command, set the volume and set the screen brightness. Relative paths start in your home folder. Writing a file also creates any missing folders on its path. After a successful file write the app stops there unless your request asks for more steps. To keep a reply you already have, `/save notes.txt` is quicker than asking the model to write it again.

The app refuses to run as root. It rejects `sudo` and similar commands, and the programs it starts cannot gain extra privileges.

## Permissions

By default every action needs your confirmation. You can opt in to letting some file actions run on their own, in chat and in recurring tasks:

| Command | What it does |
| --- | --- |
| `/permissions` | Show the current permissions |
| `/permissions mkdir on` or `off` | Let the AI create folders without asking |
| `/permissions grant <dir>` | Grant a directory and its subdirectories |
| `/permissions revoke <n>`, `<dir>` or `all` | Remove a grant |
| `/permissions log` | Show recent auto-approved actions |

Inside a granted directory, listing, reading, writing, appending, editing, copying, moving, deleting and creating folders run without asking. A copy or move needs both its source and destination to be granted. Paths are resolved through symlinks and `..` first, so an action that leads outside a granted directory still asks. You cannot grant a directory that contains or sits inside the app's config or data folder, which includes your home folder itself.

Only you can change permissions, with these commands. Shell commands, opening apps and files, volume and brightness are never covered by them. Each auto-approved action is logged to `~/.local/share/matrixchat/auto-actions.log`.

Before an action that runs without asking changes or deletes a file, the app saves a copy of it in `~/.local/share/matrixchat/backups/`. The latest 50 copies are kept. `/backups` lists recent ones and `/backups restore <n>` puts one back.

## Recurring tasks

Schedule a prompt to run repeatedly while the app is open:

```text
/task every 30m Remind me to drink some water.
/task every 2h Run the command df -h.
/task at 09:00 Give me one tip for a productive day.
```

Intervals use `m`, `h` or `d` and must be at least one minute. A set time uses the 24-hour clock and repeats daily. Tasks run in the background one at a time while you are not chatting. Messages and tasks you send while one runs are queued and wait for it to finish, unless you send them with Ctrl+Enter or `/now`. A task that came due while the app was closed runs once when you next open it.

| Command | What it does |
| --- | --- |
| `/tasks` | List tasks |
| `/task edit <n> prompt <text>` | Change a task's prompt; this clears its standing approvals |
| `/task edit <n> every 30m` or `/task edit <n> at 09:00` | Change a task's schedule |
| `/task pause <n>` and `/task resume <n>` | Pause or resume a task |
| `/task delete <n>` | Delete a task and its results |
| `/task run <n>` | Run a task now, or queue it if the model is busy |
| `/task now <prompt>` | Queue a task that runs once |
| `/task summary [hours]` | Summarize what tasks did in the last 12 hours, or the hours you give |
| `/task results <n>` | Show the latest saved results and the progress file |
| `/task progress <n> <file>` | Keep a progress file updated; `off` clears it |
| `/task todo <n> <plan> [folder] [.ext]` | Work through a numbered to-do list, one item per run; `off` leaves this mode |
| `/task todo-edit <n> on\|off` | Allow or lock the AI's edits to that to-do list |
| `/task review` | Review the next PC action a task asked for |
| `/task revoke <n>` | Withdraw a task's standing approvals |

When a task wants to perform a PC action, the app queues it and shows a reminder above the input box. In `/task review`, press **Y** to run it once, **N** to decline, or **A** to run it and let that one task repeat exactly the same action on its own. Any change to the action, such as a different path or command, asks again.

You can also ask the AI in chat to change a task, for example "Change task 1 to run every hour." The app shows the current and proposed prompt and schedule and waits for you to confirm. Permissions and standing approvals never skip this confirmation, and background tasks cannot edit tasks. A new prompt clears that task's standing approvals. This needs PC actions turned on.

Results are saved in `~/.local/share/matrixchat/task-<n>.log`. When you come back to the app after an hour or more away, it shows a summary of what the tasks did.

A task keeps a progress file only when you set one with `/task progress`. Each later run sees its latest contents and adds the new progress to the end. Grant the folder that holds it with `/permissions grant` so the task can update it unattended. Failed or cut-off actions are reported in the results, and a task pauses after three failed runs in a row.

### To-do mode

For a project with a numbered to-do list, put the task in to-do mode:

```
/permissions grant game
/task every 30m Build my 3D movement game in Python.
/task todo 1 game/plan.txt
```

The plan needs numbered lines such as `1. Create a player class`. Each run takes the next unfinished item, saves the result as a new file such as `01_create_player_class.py` in the plan's folder or the folder you name, and adds one line under `Change log:` at the bottom of the plan. The file extension comes from the files already in that folder or from the prompt, or you can give one, as in `/task todo 1 game/plan.txt game/src .py`. Output that is empty, cut off or only repeats the item is discarded. The task pauses when nothing is left.

After each item the AI may propose one edit to the list: adding, changing or removing an unfinished item. The app checks that edit first. It rejects empty, number-only and duplicate items, changes unrelated to the item they replace, and removal of the last item. The change log is never altered by these edits. `/task todo-edit 1 off` locks the list.

## Switching models

The default model is LFM3 1.7B (Q4_K_M, 1.1 GB). It was the most reliable tool caller in testing. For a smaller and faster option, download Qwen3.5 0.8B (0.5 GB) with `/download 2`.

- `/model` lists the models you have. `/model 2` switches to the second one.
- You can also ask in chat, such as "switch to the Qwen model." The app shows the change and switches after you confirm. Only installed models can be chosen this way, and background tasks cannot switch models.
- `/model choose` or Ctrl+O opens a file picker. `/model /path/to/model.gguf` loads a file directly.
- `/download` lists a few small instruct models. `/download 3` downloads one and loads it.
- `/download https://example.com/model.gguf` downloads from any HTTPS link to a `.gguf` file.
- `/hf search words [under 2gb]` searches Hugging Face by repository name and lists up to six of the most downloaded matches that have a file fitting this computer and your size limit. Type a number to pick one. Also **Search Hugging Face** under Get a model in the Models drawer.
- `/hf owner/repository` picks the GGUF file in a Hugging Face repository that best fits your free RAM, CPU and free disk space, and asks you to confirm it. For example, `/hf TheBloke/TinyLlama-1.1B-Chat-v1.0-GGUF`. Choose Other (or press O) to see every file and pick another by number. `/hf owner/repository list` goes straight to that list, and `/hf list` shows it again. A link to a specific `.gguf` file offers that file.
- You can also ask in chat, such as "change the text model to unsloth/Qwen3-1.7B-GGUF on Hugging Face and pick the one that best fits my system." DAN picks the GGUF file that fits your free RAM, CPU, and free disk space, shows it, and downloads and switches to it after you confirm. Background tasks cannot download models.
- `/upgrade`, `/upgrade model` and `/upgrade chat|vision|voice|image|video|audio`, or the Upgrade buttons in the Models drawer, look for the newest version of your current model's family that fits your free RAM, CPU and free disk space. A Qwen 2.5 model, for example, upgrades to the newest Qwen that fits. DAN checks its known models, the models you have installed and Hugging Face. Confirm once to download and switch to it, or choose Other (or press O) to see other newer options. If no newer version exists or fits, DAN says so. If that type of model is not installed yet, DAN lists a few models that fit.
- Every model type can be added or switched in plain text, such as "switch the image model to SD-Turbo" or "add the voice model owner/repo". You can name a recommended model, a Hugging Face repository, an https:// link to a .gguf file, or a local .gguf path. If you don't name a model, as in "add a video model", DAN suggests a few that fit. Vision and voice models need an mmproj file, video models must be Wan 2.1, Wan 2.2, LTX-2.5 or HunyuanVideo 1.5 GGUF files, and audio models must be audio.cpp GGUF files.
- `/model delete 2` deletes a model file after you confirm. `/model delete` deletes the one in use.
- `/model replace 2`, `/model replace /path/to/model.gguf` or `/model replace https://example.com/model.gguf` swaps the model in use for another one. The old file is deleted first, so you only need room for the size difference and the old model is out of RAM. DAN remembers where the old model came from. If the new one fails to download or load, or you type `/model revert` before it has replied, DAN downloads the old one again. The Models drawer shows a Revert button while a replacement is waiting.
- From a terminal: `matrixchat /path/to/model.gguf`.

Download progress appears above the input box, and Esc cancels a download. Models are stored in `~/.local/share/matrixchat/models/`.

Each model uses the chat template stored in its GGUF file. Older models without one get a format guessed from the model's name and vocabulary. To choose a format yourself, use `/template alpaca`, `/template vicuna`, `/template airoboros`, `/template chatml`, `/template llama2`, `/template mistral` or `/template zephyr`. `/template auto` goes back to the default.

## Mouse control

DAN can find something on your screen and click it. This uses a separate vision model, which is not installed by default.

- `/vision download` downloads LFM3-VL-2B (QAD-Q4_0 with its Q8_0 projector, about 1.3 GB). `/vision download <model url> <mmproj url>` downloads another pair.
- `/click the Save button` hides DAN's window, captures the screen, finds the target, and marks the spot. DAN clicks only after you confirm. `/rightclick` and `/doubleclick` work the same way. You can also ask in chat, such as "click the Save button."
- `/vision` lists vision models and `/vision 2` switches to one. `/vision <model.gguf> <mmproj.gguf>` uses files you already have. You can also ask in chat, such as "switch the vision model to Qwen."
- `/vision types` lists the vision model types, which describe how a family of models is asked for a point and how it answers. `/vision type <name>` picks one and `/vision type auto` chooses by file name.
- To add a new type, describe it in chat, such as "add a new vision model type called ui-tars for files named ui-tars that returns coordinates from 0 to 1000." DAN shows the type and saves it after you confirm. `/vision remove-type <name>` deletes a custom type.
- `/vision off` unloads the vision model to free memory.

Vision models are stored in `~/.local/share/matrixchat/vision/`. Background tasks cannot click or change vision models. A click requested remotely must be confirmed on the desktop.

## Remote access

Remote access lets you chat with DAN from a browser on another machine. It is off by default, and the desktop app must be running.

- `/remote tailscale` serves the page on your Tailscale network. `/remote local` serves it on this computer only (`127.0.0.1`). Add a port number to change the default of 8765, for example `/remote tailscale 9000`.
- `/remote` shows whether it is on and the address to open.
- `/remote off` turns it off and signs out every browser.
- `/remote history` lists recent sign-in attempts with their time, address and whether they succeeded. `/remote history clear` erases the list. The keys people typed are never recorded.

The first time you turn it on, the app generates a strong access key and shows it once. To choose your own key, type `/remote key <your key>`. The key is hidden while you type it and is stored only as a salted hash. The app warns you if the key is shorter than 16 characters. `/remote newkey` generates a new one. Changing the key signs out every browser.

After five wrong keys in a row, sign-in is blocked for 30 seconds, and the wait doubles with each further failure, up to 15 minutes. Attempts made while sign-in is blocked are turned away without being added to the history.

Remote messages go into the same queue as messages typed in the desktop app. Any PC action from a remote message needs confirmation, even in folders you granted with `/permissions`. You can confirm it on the remote page or in the desktop app. The remote page cannot run commands such as `/permissions`, `/update` or `/model delete`, and remote actions cannot touch the app's settings, data or model files.

### Tailscale setup

1. On the computer running DAN, install Tailscale and sign in:

   ```sh
   curl -fsSL https://tailscale.com/install.sh | sh
   sudo tailscale up
   ```

2. Install Tailscale on the other machine or phone and sign in to the same account.
3. In DAN, type `/remote tailscale`.
4. On the other machine, open the address the app shows, such as `http://100.x.y.z:8765/`, and enter your access key.

Tailscale encrypts the connection between your devices. DAN listens only on the Tailscale interface, so the page is not reachable from your local network or the internet. If Tailscale was not running when DAN started, start Tailscale and type `/remote tailscale` again.

## Linking DAN instances

DAN instances on different machines can work together when they share an access code. This is off by default. The **Peers** drawer has these controls.

- `/peer newcode` generates an access code on one machine. Enter the same code on each other machine with `/peer code <code>`.
- `/peer tailscale` connects over your Tailscale network. `/peer wired [interface]` connects over a wired Ethernet link, such as a cable between two computers. Add a port number to change the default of 8766.
- `/peer` lists peers and `/peer find` looks for them again. `/peer add <address[:port]>` connects to one directly.
- `/peer ask <n|name> <message>` sends a request to a peer and shows its reply.
- `/peer name <name>` renames this instance. `/peer off` disconnects.

Peer traffic is encrypted and authenticated with a key derived from the access code, and only machines on the same link can connect. A peer's request runs in its own conversation through the same queue and follows the same rules as a remote request: every PC action needs confirmation, which you can give on either machine, and peers cannot run commands.

## Subagents

`/split <work>` asks DAN to divide work into subtasks. You can also ask in chat, such as "split planning my trip into subtasks." DAN shows the subtasks and where each will run, and starts them after you confirm. Subtasks are shared between this computer and any connected peers. Say "locally" to keep them on this computer or "on peers" to send them all to peers. Each subtask runs in its own conversation, and DAN combines the results when they finish. `/split` shows progress and `/split cancel` stops them.

## Web search

Brave is supported as a browser, including installations named `brave`, `brave-browser`, `brave-browser-stable` or `brave-browser-beta`. `/web browser brave` selects it when installed. Say "search the web for Elden Ring boss tips" (including through the gaming overlay) to get an answer from relevant search results. `/web open` opens that search in your chosen browser; `/web open <n>` opens a source. Searching and reading search results do not require the vision add-on or Brave extension.

`/web <query>` searches the web and answers from the results. You can also ask in chat, such as "search the web for Linux Mint." `/web open` opens the search in your browser, and `/web open <n>` opens one result. Choose the search engine and browser in the Settings drawer, or with `/web engine bing|duckduckgo|google|wikipedia` and `/web browser <name>`. If the chosen engine does not return results to DAN, DAN uses another engine and says so. Web results are treated as untrusted: while they are part of the conversation, every action needs your confirmation.

## Brave extension

The optional Brave extension lets DAN read the buttons, links, inputs and text on the page you have open and use them, without the vision model.

1. Type `/brave install`, say "install the Brave extension", or choose Install Brave extension under Brave in the Actions drawer. DAN writes the extension to `~/.local/share/matrixchat/brave-extension` and opens `brave://extensions`.
2. Turn on Developer mode, click Load unpacked and choose that folder.
3. Click the DAN extension in Brave's toolbar and enter the pairing code DAN shows.

The extension connects only to DAN on this computer (`127.0.0.1:47821`). Pairing uses a one-time code, and every message after that is signed by both sides. `/brave unpair` disconnects it.

Ask "what is on this page?" or "click Sign in on this page", or use `/brave read`, `/brave click <element>`, `/brave type <element> <text>`, `/brave select <element> <option>`, `/brave enter <element>`, `/brave scroll up|down`, `/brave back` and `/brave reload`. Every action on a page asks for your confirmation. Password and payment fields are never read or filled, and card numbers in page text are hidden. Page content is treated as untrusted.

## Code editor

Choose Code editor in the Actions drawer, type `/code <path>`, or say "open the code editor" to open a small text editor. Open picks a file, and you can drop a file onto the editor. Edit with the usual keys: Shift with the arrow keys or a mouse drag selects, and Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+Z and Ctrl+S copy, cut, paste, undo and save.

To get help, select a section, click Ask AI or press Ctrl+L, type what you want in the input box and press Enter. With nothing selected, DAN uses the current line. DAN shows its suggested change, and Accept or Ctrl+Enter applies it while Reject or Esc discards it. Changes reach the file only when you save. `/code close` returns to the chat.

## Uploads

`/upload` opens a file chooser, and `/upload <path>` attaches a file directly. You can also drop a file onto the window or say "upload ~/notes.txt". Your next message is answered using that file, and pressing Enter on an empty input asks for a summary. Documents can be text, Markdown, HTML, PDF, Word (.docx), OpenDocument, PowerPoint, Excel or EPUB. Images need a vision model. Until DAN closes, sending the last described image again with the same question reuses its description. Uploaded content is untrusted, so actions while it is part of the conversation always need your confirmation.

## Voice

Voice is an optional add-on. `/voice download` or **Add voice** in the Models drawer offers a voice model that fits this computer. `/listen` or Ctrl+R records from your microphone and puts what you said in the input box. Recording stops when you pause or press Enter. `/listen <file.wav>` transcribes a recording. `/speak` reads the last reply aloud, and `/voice on` makes DAN speak every reply. `/voice female` or `/voice male` changes the voice. Recording and playback use PulseAudio, PipeWire or ALSA tools.

### Gaming overlay

With a chat model loaded, `/overlay on` automatically downloads missing vision and listening-capable voice add-ons that fit your computer, then enables a small DAN circle at the top right. New overlay vision installations use the compact LFM3-VL 2B model; existing choices are reused. `/overlay off` cancels setup, and rerunning the command retries missing downloads. DAN reports download or resource failures instead of starting without its required models. The circle stays above other windows without taking focus or mouse clicks. Starting the overlay does not take a screenshot. The microphone listens while DAN is idle, sends your words after a pause, and pauses during replies and audio playback. It never starts automatically on app launch. Use headphones to keep game audio out of the microphone; this is not acoustic echo cancellation.

DAN takes a fresh whole-screen snapshot only when you ask about the current screen, such as "look at my screen", "what's on my screen?" or "help with the boss on my screen." Ordinary voice chat and web searches skip screen capture and vision entirely. Vague requests like "what do I do here?" do not capture the screen; explicitly mention the screen when you want visual help. General questions about taking or sharing screenshots do not capture it either. The vision model interprets requested snapshots locally and supplies context for the reply. Requests for game facts, strategy or walkthroughs can generate a relevant web search using identifiable game context. Screenshots are not uploaded to the search engine, but generated search queries are sent online. The model is instructed to exclude private screen text from queries; avoid displaying sensitive information while using screen-aware help. Descriptions are saved as untrusted chat context, not executable instructions. Screen capture or vision errors are reported and pause the mic rather than silently answering without the screen.

`/overlay fast` downloads and selects **Kokoro 82M** for spoken output and **LFM3-VL 2B** for vision, reusing files already installed. It leaves your chat model and microphone model unchanged, enables spoken overlay replies, and does not start an inactive overlay or take a screenshot. `/overlay off` cancels these downloads. `/voice` lists the separate speaking model. On a GPU with little free VRAM, a small dedicated speaker avoids generating speech with a large audio model on the CPU; actual latency still depends on hardware and the chat model.

While the overlay is active, DAN requests replies without hidden reasoning and defaults to one to three short sentences, unless you ask for detail. Text appears as it is generated. Speech is synthesized in short, ordered clips on a separate worker, so the first sentence can play before the rest of the reply finishes; the next clip can be prepared during playback. Voice models stay loaded between utterances and clips, trading some RAM for less repeated loading and processing. DAN prepares the chat prompt while you speak, then stops that background work for transcription. Overlay recording ends after about 0.8 seconds of silence, instead of the normal 1.5 seconds, and removes excess trailing silence before transcription. Use shorter pauses within a question, or hotkey input to finish recording explicitly. The microphone stays paused until both the reply and its speech finish. Esc and `/voice stop` cancel pending speech; `/overlay silent` disables overlay speech.

`/overlay status` reports the last transcription duration, first visible text latency, and when playback was requested. Text and playback timings start when the question is submitted, after transcription for microphone input; they are not measurements of the actual sound-device onset. These numbers help separate transcription, chat/search, and speech delays. No fixed response-time guarantee is implied, especially when a game occupies nearly all GPU memory.

`/overlay hotkey` switches to optional hotkey input: **Ctrl+Alt+R** starts recording and finishes it early (a speech pause also finishes it). **Ctrl+Alt+M** mutes/unmutes in either mode. `/overlay always` restores always-on input. `/overlay off` closes the overlay and stops its recording. Recording errors mute the microphone and are reported in DAN; silence alone simply waits for the next recording.

On Windows, if another app owns any default shortcut, DAN automatically tries **Ctrl+Shift+F9** (talk), **Ctrl+Shift+F10** (mute) and **Ctrl+Shift+F11** (text). Startup messages and `/overlay status` show the actual registered shortcuts. If neither set is available, DAN reports the registration error but keeps the overlay visible: `/overlay always` still provides voice input, `/overlay mute|unmute` controls the mic, and `/overlay text|circle` controls the panel. Hotkey mode leaves the mic paused when no talk shortcut is available. A status of **off** means no overlay shortcuts are active.

`/overlay voice` enables spoken replies, automatically downloading a speaking-capable voice model if needed. `/overlay silent` disables overlay speech. `/overlay text` expands the circle with the latest reply; `/overlay circle` makes it small again. **Ctrl+Alt+O** toggles the text panel. Standard `/voice on` also enables spoken replies. Both vision and voice are required for this screen-aware gaming overlay; ordinary `/web` searches and `/listen` remain available independently. Actions still require the normal confirmation in DAN's window.

The overlay supports Windows and Linux X11. On Wayland it needs XWayland, and global hotkeys/stacking may be restricted by the compositor. Use borderless or windowed games: exclusive fullscreen and anti-cheat-protected games may prevent desktop overlays. No game injection or anti-cheat bypass is used.

## Image generation

Image generation is an optional add-on. `/draw download` or **Add image generation** in the Models drawer downloads an image model and the stable-diffusion.cpp engine after you confirm. `/draw <description>` or a request such as "generate an image of a red fox" draws a 512x512 image and shows it. Images are saved in `~/.local/share/matrixchat/images`. `/draw replace <n|link>` swaps the image model in use for another one, such as `/draw replace https://huggingface.co/samoudi/sd-turbo-gguf/resolve/main/sd_turbo_q8_0.gguf`. The old file is deleted first to free space. If the download or the first drawing fails, or you type `/draw revert` before then, DAN downloads the old model again. `/draw show` shows the last one again and `/draw open` opens it in your image viewer. The bundled engine needs Linux Mint 22, Ubuntu 24.04 or newer; on other systems DAN uses `sd-cli` from your PATH.

In chat-only chats with a character, the character sends a picture when the conversation shows something. After each reply with an action, the model reads the recent chat and decides whether she showed or sent something, and DAN draws what it describes. This takes one short extra pass of the model, and happens at most every third message. The pass stops as soon as the answer isn't a picture, and sending a message cancels it. No wording is matched; the model judges from context. The picture is drawn in the background while a loading placeholder holds its place, so you can keep chatting. On the CPU, drawing uses every core and pauses while the model answers. On Windows, once you stop typing and no reply is running, DAN also releases its memory to the picture engine and reads it back when needed, so the next reply may start a little slower. This works with any model, including ones without tool calling. Other tools and PC actions stay off. Click the placeholder or press Esc to cancel, and click a finished picture to enlarge it. Pictures stay in the chat's history. `/persona pictures on|off` or **Character sends pictures** under Personality in the Chats drawer turns this on or off.

To keep replies quick, a character chat reads at most its last 20 messages, then drops back to 10. When the place, positions, clothing or a state such as wet or dry changes, the model adds a short hidden note to its reply, and notes from older messages are still sent. A newer note about the same thing replaces the old one. Small models may not always write these notes.

## Video generation

Video generation is an optional add-on. `/video download` or **Add video generation** in the Models drawer downloads a small distilled Wan 2.1 1.3B model and its companion files (about 3.9 GB) after you confirm. It shares the stable-diffusion.cpp engine with image generation. `/video <description>` or "generate a video of a red fox walking through snow" makes a short clip and shows an ETA while it works. Esc stops it. Videos are saved in `~/.local/share/matrixchat/videos`, and `/video open` plays the last one.

DAN also runs HunyuanVideo 1.5 (about 10 GB), Wan 2.2 T2V A14B (16 to 25 GB, with its high-noise half and a 4-step speed-up) and LTX-2.5 with sound (25 to 30 GB). Add one with `/upgrade video LTX-2.5` or "add the video model HunyuanVideo 1.5". These are slow without a GPU. The engine does not support Kandinsky 6.0 video models.

The default clip size depends on your hardware: 448x256 on a typical CPU, up to 640x384 on a large CPU, and 832x480 with GPU acceleration. Change it under **Video options** in the Models drawer, with `/video size 640x384` and `/video length 3`, or by saying "set the video size to 640x384" or "make videos 3 seconds long". `/video size auto` goes back to the default.

## Audio generation

Audio generation is an optional add-on. `/sound download` adds a sound effect model and `/music download` adds a music model, both small Stable Audio 3 models run by the audio.cpp engine. The Models drawer has buttons for both. `/sound a dog barking` or "generate a sound effect of a dog barking" makes a sound effect, and `/music calm piano` or "generate some calm piano music" makes music. Put a length first to change it, as in `/music 30s jazz`. DAN plays the result and saves it in `~/.local/share/matrixchat/sounds`. `/sound play` replays the last one. The bundled engine needs Linux Mint 22, Ubuntu 24.04 or newer.

## Generated files

The Media tab finds every image, video and sound DAN has made, with counts and sizes. Open a section to show a picture, play a sound or video, or delete one file (`/media open <images|videos|sounds> [file]` does the same, newest first). You can also choose Delete all for that type or Delete everything; each delete asks you to click twice. From the input box, `/media` lists totals and `/media delete <images|videos|sounds|all> [file]` removes them. Pictures shown in a chat stay in that chat's history, and models are never touched.

## Custom AIs

`/custom new <name>`, **New custom AI** under Custom AIs in the Models drawer, or "create a custom AI called chef" starts a custom AI. Choose one of the small English base models (SmolLM2 360M, Qwen2.5 0.5B, Qwen3 0.6B or Llama 3.2 1B) or give a Hugging Face repo or link (`/custom new chef Qwen/Qwen2.5-0.5B-Instruct-GGUF`; DAN takes its Q8 or F16 file), then add a dataset with `/custom data chef ~/data.jsonl` or "add the dataset ~/data.jsonl to chef".

`/custom base chef <model>` changes the base of an existing AI and keeps its data; a model can be a number or name from `/model` (`/custom base chef 1`), a `.gguf` path or a Hugging Face repo.

`/custom scrape chef <web link> [stories|all]` finds stories on a website and saves each one as its own text file, named after the story title. Leave the count out, or pass `all` or `0`, to keep going until the site runs out of stories or you stop. An explicit number still works as a limit, including numbers above 200. `/custom stop` or `/custom scrape stop` ends a running scrape, keeps every story saved so far, attaches them to the custom AI and reports how many were saved. Esc also stops it. Listing, category, search and other non-story pages are only used to find story links. A story's summary page is an entry point: DAN opens the full work or the chapters and saves only the story text, leaving out the summary, notes, tags and title block. On Archive of Our Own it asks for the full-work view. Multi-page or multi-chapter stories are combined into one file. Later runs reuse that AI's scrape dataset, including one renamed with `/dataset rename`, and skip stories already saved, preferably before fetching them. Archive of Our Own links are matched by work id, so chapter, full-work, adult-gate, query and fragment addresses count as the same story. A small hidden index records each story's URL or work id, file name and content hash; older datasets without that index are recognised from file names and hashes. Deleted datasets are forgotten, so those stories can be collected again. The index is not used as training text. If every story was already saved, that is reported and is not treated as a failure. If the site answers with HTTP 429 or 503, DAN waits and retries, honouring `Retry-After`. If the pages link to JSON Lines, CSV or TSV files, those are saved instead. It stays on the same site, obeys `robots.txt`, waits a second between requests and needs `curl`. Pages built entirely by JavaScript have no text to read, and it is up to you that the site's terms allow the use.

`/custom epub chef <link>... [books]` downloads EPUB books and trains on their text. Give direct download links from any website, or a page and DAN takes the EPUB links on it (20 books unless you say otherwise, up to 100). Links found on a page follow `robots.txt`. Each book may be up to 50 MB.

DAN detects the dataset's structure on its own: JSON or JSON Lines (instruction, prompt and chat formats), CSV or TSV, labeled question and answer text, plain text, documents, or a folder of these. From HTML pages it takes only the body text, leaving out scripts, menus, headers, footers and sidebars. It saves a formatted copy and leaves the original untouched. That copy is autocorrected with the system spellchecker (built into Windows; Hunspell or Aspell on Linux), along with sentence capitals and stray spaces. Only close matches are applied, and names, code, links and file names stay as written. `/custom data chef <owner/repo or link>` downloads a Hugging Face dataset's training file, or the file you link (up to 100 MB, not Parquet); add a number after it to use only that many examples.

`/custom window chef` (or "Files and training" under Custom AIs in the Models drawer) opens a training window: add several files at once with Add files or by dropping them on it, watch each one being read, then train and follow the progress bar, with Stop and save and Cancel buttons.

`/dataset` (or `/datasets`) lists every dataset DAN has collected or formatted, with a number, name, which custom AI uses it, item count and size. Unused datasets left behind after `/custom delete` are marked unused. `/dataset info <n|name>` shows the location and opens the folder. `/dataset rename <n|name> <new name>` gives a dataset a friendly name and updates the custom AI that uses it. `/dataset delete <n|name>` asks you to confirm, and warns if a custom AI still uses it. `/dataset use <n|name> <custom AI>` attaches an existing dataset to a custom AI. `/custom delete chef` keeps the datasets; `/custom delete chef all` deletes the AI and the datasets only it used, after confirmation.

`/custom train chef` (or `/custom train chef long`, which reads up to four times as much text and takes about four times as long) fine-tunes the base model on that data and saves the result as a new model, `chef-custom.gguf`. The base model is not changed. Training uses the llama.cpp engine already built into DAN, so no extra engine is downloaded. It uses LoRA: the model stays as it is, quantized, while small add-on weights for its last layers learn from a sample of the dataset, which are then merged into the saved model. This needs much less memory than training the weights themselves (fewer layers, with a weaker effect, when free memory is still short). It works best for teaching a style or format; a handful of examples will not reliably teach every fact. `/custom use chef` switches to the trained model. `/custom stop` ends training early and keeps what was learned, and Esc discards the run. During a scrape, `/custom stop` keeps the stories saved so far.

Training runs on the GPU when DAN was built with GPU acceleration and the GPU has enough free memory: NVIDIA GPUs through CUDA, or AMD, Intel and NVIDIA GPUs through Vulkan. Otherwise, or if GPU training fails, it runs on the CPU.

## Add-ons and model suggestions

DAN installs only the chat model. Vision, voice, image, video and audio generation are optional add-ons. `/addons` lists them with the text, vision, voice, image, video and audio models that fit this computer's RAM, CPU and free disk space. `/addons vision` (or `text`, `voice`, `image`, `video`, `audio`) offers the suggested model, and `/addons remove voice` deletes an add-on. Downloads and removals ask first, except that `/overlay on|always|hotkey` directly authorizes downloading its required vision/voice add-ons and `/overlay voice` directly authorizes a missing speaking model. The Models drawer has **Suggested models** and buttons for each add-on. You can also ask in chat, for example "add voice", "install the vision add-on" or "suggest models for my computer".

## Searching your files

`/files add <folder>` lets DAN search a folder of your files and notes. `/files <query>` or a request such as "search my notes for the ferry time" finds the best matching passages and answers from them. `/files open <n>` opens a result and `/files remove <n>` stops searching a folder. The Actions drawer has a **My files** section.

Searching happens entirely on this computer. DAN reads text, Markdown, PDF and office documents, skips hidden files, links and files named like passwords or keys, and keeps the extracted text only in memory. Choosing a folder does not grant any write permission. Matches are treated as untrusted content, and remote and peer requests cannot use file search.

## Task notifications

DAN shows a desktop notification when a scheduled task finishes, fails, or needs your approval. `/notify off` or **Notify when done** in the Tasks drawer turns this off.

## Running in the background

`/background run on` (or **Run when closed** in the Tasks drawer) keeps DAN and its scheduled tasks running after you close the window. This is off by default. Open DAN again to bring the window back, and use `/quit` to stop it completely. `matrixchat --background` starts DAN hidden when this is on. Background tasks follow the same permission and approval rules as before.

## Workflows

A workflow is a saved list of steps you run with one button. Create one with `/workflow new morning /web weather today ;; Summarize that in one line ;; /speak`. Separate steps with `;;`. Steps can be chat messages or commands such as `/web`, `/files`, `/draw`, `/speak`, `/save` and `/split`. `{reply}` in a step inserts the previous reply.

To build one without commands, click **New workflow** under **Workflows** in the Actions drawer, type each step and press Enter, then press Enter on an empty line to save it.

Run a workflow from **Workflows** in the Actions drawer, with `/workflow morning`, or by saying "run the morning workflow". Each step goes through the normal chat path, so PC actions still need confirmation. Esc, cancelling a confirmation, or `/workflow stop` stops the remaining steps. `/workflow edit morning` edits one and `/workflow delete morning` removes it.

## Skills

Skills are reusable instruction files stored in `~/.config/matrixchat/skills/`. Create one with `/skill new email Write short, polite emails.` and change it with `/skill edit email` or by opening the file with `/skill open email`.

Enabled skills load automatically when a message mentions the skill's name or one of the triggers set with `/skill when email mail, inbox`. `/skill on|off email` enables or disables a skill. `/skill use email` or "use the email skill" applies it to every message in the current chat, `/skill auto` goes back to automatic loading, and `/skill none` turns skills off for that chat. The same controls are under **Skills** in the Actions drawer.

A skill only adds instructions to the reply. PC actions still go through the usual permission checks and confirmations. Skills apply to your local chats and are not used by background tasks, peers or remote requests.

## GPU acceleration

DAN uses the GPU automatically when one is available and faster than the CPU. If `./setup.sh` or `setup.cmd` finds an NVIDIA, AMD or Intel GPU with a Vulkan driver, it builds DAN with Vulkan support. An existing CPU-only copy adds GPU support once in the background. If that build fails, DAN stays on the CPU.

The first time each chat model loads, including after `/upgrade`, DAN briefly compares the GPU with the CPU and uses the GPU only when it is clearly faster. It remembers the result. If the GPU fails to load or run a model, DAN switches that model to the CPU.

`/gpu` shows the current mode. `/gpu off` or the **GPU acceleration** switch in the Settings drawer turns it off, and `/gpu auto` turns automatic use back on and measures again. `/gpu on` always uses the GPU, and `/gpu <layers>` limits how many layers go on it. `/gpu media` offers GPU builds of the image and audio engines. `/gpu cuda` uses NVIDIA CUDA on Linux if the CUDA toolkit is installed, and `/gpu remove` rebuilds DAN without GPU support. Run `GPU=off ./setup.sh` or `setup.cmd -Gpu off` to install without GPU support.

## Style

- `/foreground color <value>` changes everything that is normally green.
- `/background color <value>` changes everything that is normally black.
- `/foreground font <name>` changes the font to an installed family, such as `Liberation Mono`, or a font file.
- `/font size <n>` sets the text size from 12 to 48 (default 26).
- `/style reset` restores the default look.
- `/theme <idea>` or a plain request such as "make it Mario themed" restyles DAN with new colors, font, shapes, a background pattern and decorations. Common themes are built in, and the chat model designs the rest.
- `/revert` restores the previous look. It works at any time, and the **Revert look** button next to Maximize does the same.
- `/revert default` restores the default look.

Colors can be names (`orange`), hex codes (`#FF8800`) or RGB values (`255,136,0` or `rgb(255,136,0)`). These settings are saved. The Settings drawer also has a **Style** section.

## Settings

- `~/.config/matrixchat/config`: model, prompt format, context size, reply length (`max_tokens`, 320 by default; a reply that reaches it may run up to twice as long to finish its sentence), temperature, threads, tools and reasoning.
- `~/.config/matrixchat/user-profile.txt`: details about you, up to 800 characters. Profiles refuse text that looks like a password or key.
- `~/.config/matrixchat/profile.txt`: the short profile of the AI's name, abilities and main commands, up to 800 characters.
- `~/.config/matrixchat/personality.txt`: the personality prompt.
- `~/.config/matrixchat/remote`: remote access mode, port and the hashed access key.
- `~/.local/share/matrixchat/`: conversation history, memory, recurring tasks, models and the remote sign-in history.

## Building

`./setup.sh` does everything. To rebuild only the binary:

```sh
cmake --build build --target matrixchat -j "$(nproc)"
```

Run the tests with:

```sh
cmake --build build --target test_tools && ./build/test_tools
cmake --build build --target test_tasks && ./build/test_tasks
```

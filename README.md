# Matrix Chat

A small Linux desktop app for chatting with a local AI model. Replies appear as a green, tilted crawl on a black background. Inference runs on your own machine with [llama.cpp](https://github.com/ggml-org/llama.cpp).

## Install on Linux Mint

Open a terminal as your normal user and run:

```sh
sudo apt update && sudo apt install -y git
git clone https://github.com/HyperEscanorSimp/DANnshit.git
cd DANnshit
./setup.sh
```

`setup.sh` installs any missing build packages, downloads llama.cpp and the default model (LFM3 1.7B, Q4_K_M, about 1.1 GB), builds the app, and adds **MatrixChat** to the applications menu.

Start it from the menu or with:

```sh
~/.local/bin/matrixchat
```

To update an existing install, close the app and run this from the `DANnshit` folder:

```sh
git pull
./setup.sh
```

Updating replaces only the app. Your settings, history, memory, recurring tasks and models stay in place.

To remove it:

```sh
./setup.sh --uninstall          # keeps settings, history and models
./setup.sh --uninstall --purge  # also deletes settings, history and models
```

## Using it

Type in the box and press Enter. Scroll back with the mouse wheel, Up/Down or PgUp/PgDn, and press Ctrl+End to return to the latest message. Esc stops a reply. Ctrl+V pastes and Ctrl+Q quits. Click **Maximize** above the input box or press F11 to maximize or restore the window.

| Command | What it does |
| --- | --- |
| `/help` | List commands |
| `/memory` | Show long-term memory |
| `/remember <fact>` | Save a fact |
| `/forget <n>` or `/forget all` | Remove one memory or clear them all |
| `/personality [text]` | Show or change the personality; `reset` restores the default |
| `/clear` | Erase conversation history |
| `/tools on` or `/tools off` | Allow or block PC actions |
| `/quit` | Exit |

Simple statements such as "my name is ..." or "remember that ..." are saved to memory automatically.

## PC actions

Ask in plain language, for example "open Firefox", "read Documents/notes.txt", "run df -h" or "set the volume to 40". The app shows the exact action and waits. Press **Y** to run it or **N** to cancel. You can relax this for some file actions with [permissions](#permissions).

Available actions: open an app, open a file, list a folder, read, write, copy, move and delete files, create a folder, run a shell command, set the volume and set the screen brightness. Relative paths start in your home folder.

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

Inside a granted directory, listing, reading, writing, copying, moving, deleting and creating folders run without asking. A copy or move needs both its source and destination to be granted. Paths are resolved through symlinks and `..` first, so an action that leads outside a granted directory still asks. You cannot grant a directory that contains or sits inside the app's config or data folder, which includes your home folder itself.

Only you can change permissions, with these commands. Shell commands, opening apps and files, volume and brightness are never covered by them. Each auto-approved action is logged to `~/.local/share/matrixchat/auto-actions.log`.

## Recurring tasks

Schedule a prompt to run repeatedly while the app is open:

```text
/task every 30m Remind me to drink some water.
/task every 2h Run the command df -h.
/task at 09:00 Give me one tip for a productive day.
```

Intervals use `m`, `h` or `d` and must be at least one minute. A set time uses the 24-hour clock and repeats daily. Tasks run in the background one at a time while you are not chatting. Sending a message interrupts a running task, which then tries again shortly. A task that came due while the app was closed runs once when you next open it.

| Command | What it does |
| --- | --- |
| `/tasks` | List tasks |
| `/task pause <n>` and `/task resume <n>` | Pause or resume a task |
| `/task delete <n>` | Delete a task and its results |
| `/task run <n>` | Run a task now |
| `/task results <n>` | Show the latest saved results and the progress file |
| `/task progress <n> <file>` | Keep a progress file updated; `off` clears it |
| `/task review` | Review the next PC action a task asked for |
| `/task revoke <n>` | Withdraw a task's standing approvals |

When a task wants to perform a PC action, the app queues it and shows a reminder above the input box. In `/task review`, press **Y** to run it once, **N** to decline, or **A** to run it and let that one task repeat exactly the same action on its own. Any change to the action, such as a different path or command, asks again.

Results are saved in `~/.local/share/matrixchat/task-<n>.log`.

A task's progress file is the file it writes, or the one you set with `/task progress`. Each later run sees the latest contents and adds its new progress to the end. Grant the folder that holds it with `/permissions grant` so the task can update it unattended. Failed or cut-off actions are reported in the results.

## Switching models

The default model is LFM3 1.7B (Q4_K_M, 1.1 GB). It was the most reliable tool caller in testing. For a smaller and faster option, download Qwen3.5 0.8B (0.5 GB) with `/download 2`.

- `/model` lists the models you have. `/model 2` switches to the second one.
- `/model choose` or Ctrl+O opens a file picker. `/model /path/to/model.gguf` loads a file directly.
- `/download` lists a few small instruct models. `/download 3` downloads one and loads it.
- `/download https://example.com/model.gguf` downloads from any HTTPS link to a `.gguf` file.
- `/hf owner/repository` lists the GGUF files in a Hugging Face repository, for example `/hf TheBloke/TinyLlama-1.1B-Chat-v1.0-GGUF`. `/hf 4` downloads and loads the fourth file.
- `/model delete 2` deletes a model file after you confirm. `/model delete` deletes the one in use.
- From a terminal: `matrixchat /path/to/model.gguf`.

Download progress appears above the input box, and Esc cancels a download. Models are stored in `~/.local/share/matrixchat/models/`.

Each model uses the chat template stored in its GGUF file. Older models without one get a format guessed from the file name. To choose a format yourself, use `/template alpaca`, `/template vicuna`, `/template chatml`, `/template llama2`, `/template mistral` or `/template zephyr`. `/template auto` goes back to the default.

## Settings

- `~/.config/matrixchat/config`: model, prompt format, context size, reply length, temperature, threads, tools and reasoning.
- `~/.config/matrixchat/personality.txt`: the personality prompt.
- `~/.local/share/matrixchat/`: conversation history, memory, recurring tasks and models.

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

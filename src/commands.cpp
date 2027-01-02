#include "commands.h"

#include <algorithm>
#include <cstring>
#include <sstream>

// Single source of truth for /help. Add a row here when a new slash command
// or subcommand is handled, so it cannot silently go missing from the list.
static const CommandHelp kCommands[] = {
    {"Help", "/help", "", "/help", "List every command, grouped by category"},

    {"Chat and conversation", "/chat", "/chats", "/chat [list]", "List your chats"},
    {"Chat and conversation", "/chat", "", "/chat new", "Start a new chat"},
    {"Chat and conversation", "/new", "", "/new", "Start a new chat"},
    {"Chat and conversation", "/chat", "", "/chat <n>", "Open another chat"},
    {"Chat and conversation", "/chat", "", "/chat delete [n]", "Delete a chat"},
    {"Chat and conversation", "/chat", "", "/chat only on|off|new", "Chat-only mode with no PC actions or tools"},
    {"Chat and conversation", "/find", "", "/find <words>", "Search all chats"},
    {"Chat and conversation", "/find", "", "/find <n>", "Open a search result"},
    {"Chat and conversation", "/clear", "", "/clear", "Clear the current chat"},
    {"Chat and conversation", "/copy", "", "/copy [n]", "Copy the last reply, or the nth most recent"},
    {"Chat and conversation", "/retry", "", "/retry", "Put your last message back in the text box"},
    {"Chat and conversation", "/up", "", "/up", "Like the last reply and keep it to train on"},
    {"Chat and conversation", "/down", "", "/down", "Dislike the last reply and get another"},
    {"Chat and conversation", "/save", "", "/save <file>", "Save the last reply to a file"},
    {"Chat and conversation", "/queue", "", "/queue [clear]", "Show or clear queued messages and tasks"},
    {"Chat and conversation", "/now", "", "/now <message>", "Pause the current work and run this first"},
    {"Chat and conversation", "/i", "", "/i <word>", "Italicize a word in your message"},
    {"Chat and conversation", "/b", "", "/b <word>", "Bold a word in your message"},

    {"Memory and identity", "/memory", "", "/memory", "Show long-term memory"},
    {"Memory and identity", "/memory", "", "/memory clear", "Clear long-term memory"},
    {"Memory and identity", "/remember", "", "/remember <fact>", "Save a fact to memory"},
    {"Memory and identity", "/forget", "", "/forget <n|all>", "Remove one memory or clear all"},
    {"Memory and identity", "/profile", "", "/profile [text]", "Show or replace what the AI knows about itself"},
    {"Memory and identity", "/profile", "", "/profile edit", "Edit the current profile"},
    {"Memory and identity", "/profile", "", "/profile reset", "Restore the default profile"},
    {"Memory and identity", "/profile", "", "/profile user [text]", "Show or set details about you"},
    {"Memory and identity", "/profile", "", "/profile user edit", "Edit the details about you"},
    {"Memory and identity", "/profile", "", "/profile user clear", "Remove the details about you"},
    {"Memory and identity", "/personality", "", "/personality [text]", "Show or set the personality"},
    {"Memory and identity", "/personality", "", "/personality reset", "Restore the default personality"},
    {"Memory and identity", "/name", "", "/name [your name]", "The [name] tag on your messages"},
    {"Memory and identity", "/ainame", "", "/ainame [name]", "Name the AI in this chat"},

    {"Characters", "/persona", "/character", "/persona [preset]", "Give a chat-only chat its own character"},
    {"Characters", "/persona", "", "/persona show", "Show this chat's character and presets"},
    {"Characters", "/persona", "", "/persona name <name>", "Set the character's name"},
    {"Characters", "/persona", "", "/persona desc <text>", "Replace the character's description"},
    {"Characters", "/persona", "", "/persona add <text>", "Append to the character's description"},
    {"Characters", "/persona", "", "/persona trait <trait>", "Add or remove a personality trait"},
    {"Characters", "/persona", "", "/persona gender male|female|none", "Set the character's gender"},
    {"Characters", "/persona", "", "/persona age <years>|none", "Set the character's age"},
    {"Characters", "/persona", "", "/persona edit", "Open the character window"},
    {"Characters", "/persona", "", "/persona picture [path]", "Set or choose the character's picture"},
    {"Characters", "/persona", "", "/persona generate", "Draw the character's picture"},
    {"Characters", "/persona", "", "/persona pictures on|off", "Let characters send pictures in chat"},
    {"Characters", "/persona", "", "/persona pictures stop", "Stop a picture that is being drawn"},
    {"Characters", "/persona", "", "/persona cast <who>|none", "Have the AI also play other characters"},
    {"Characters", "/persona", "", "/persona style scene|text", "Play as a live scene or as text messages"},
    {"Characters", "/persona", "", "/persona reset", "Return this chat to the default personality"},

    {"Models", "/model", "/models", "/model [n|path]", "List models or switch to one"},
    {"Models", "/model", "", "/model choose", "Pick a GGUF file"},
    {"Models", "/model", "", "/model delete [n]", "Delete a model file"},
    {"Models", "/model", "", "/model replace [n|link]", "Swap the current model for another"},
    {"Models", "/model", "", "/model revert", "Go back to the previous model"},
    {"Models", "/download", "", "/download [n|url]", "Download and load a model"},
    {"Models", "/hf", "", "/hf <owner/repo>", "Pick the best GGUF file in a Hugging Face repo"},
    {"Models", "/hf", "", "/hf list", "List that repo's files"},
    {"Models", "/hf", "", "/hf <n>", "Download file n from the listed repo"},
    {"Models", "/hf", "", "/hf search <words> [under 2gb]", "Find models that fit this computer"},
    {"Models", "/template", "", "/template [name]", "Choose the prompt format"},
    {"Models", "/upgrade", "", "/upgrade model|<type>", "Get the newest version of this model family that fits"},
    {"Models", "/optimize", "", "/optimize speed", "Pick a faster version of the loaded model"},
    {"Models", "/addons", "/addon /suggest", "/addons [kind]", "Suggest models that fit and add or remove add-ons"},
    {"Models", "/addons", "", "/addons remove <kind>", "Remove a vision, voice, image, video or audio add-on"},
    {"Models", "/vision", "", "/vision [n|path]", "List or switch vision models"},
    {"Models", "/vision", "", "/vision download", "Download a vision model"},
    {"Models", "/vision", "", "/vision off", "Unload the vision model"},
    {"Models", "/vision", "", "/vision types", "List vision model types"},
    {"Models", "/vision", "", "/vision type <name|auto>", "Pick a vision model type"},
    {"Models", "/vision", "", "/vision remove-type <name>", "Remove a custom vision model type"},
    {"Models", "/gpu", "", "/gpu [auto|on|off]", "Show or set GPU acceleration"},
    {"Models", "/gpu", "", "/gpu <layers>", "Use the GPU with this many layers"},
    {"Models", "/gpu", "", "/gpu media", "Add GPU engines for image and audio generation"},
    {"Models", "/gpu", "", "/gpu cuda|vulkan|remove", "Build or remove a GPU backend"},
    {"Models", "/specs", "", "/specs", "Show this computer's CPU, RAM, disk and GPU"},

    {"Training and datasets", "/custom", "", "/custom [list]", "List custom AIs"},
    {"Training and datasets", "/custom", "", "/custom new <name> [base]", "Create a custom AI from a chat or image model"},
    {"Training and datasets", "/custom", "", "/custom base <name> <model>", "Set or change a custom AI's base model"},
    {"Training and datasets", "/custom", "", "/custom data <name> <path|repo|link> [examples]", "Add data, or tagged pictures for an image model"},
    {"Training and datasets", "/custom", "", "/custom scrape <name> <web link> [stories|all]", "Save stories until the site ends or you stop, or booru pictures for an image model"},
    {"Training and datasets", "/custom", "", "/custom scrape stop", "Stop a running scrape and keep the stories saved so far"},
    {"Training and datasets", "/custom", "", "/custom epub <name> <link>... [books]", "Download EPUB books as training data"},
    {"Training and datasets", "/custom", "", "/custom window <name>", "Open the training window for a custom AI"},
    {"Training and datasets", "/custom", "", "/custom train <name> [long]", "Fine-tune a custom AI on its dataset"},
    {"Training and datasets", "/custom", "", "/custom use <name>", "Switch to a trained custom AI"},
    {"Training and datasets", "/custom", "", "/custom info <name>", "Show a custom AI's details"},
    {"Training and datasets", "/custom", "", "/custom clear <name>", "Clear a custom AI's formatted dataset"},
    {"Training and datasets", "/custom", "", "/custom delete <name>", "Delete a custom AI and keep its datasets"},
    {"Training and datasets", "/custom", "", "/custom delete <name> all", "Delete a custom AI and the datasets only it used"},
    {"Training and datasets", "/custom", "", "/custom stop", "Stop training after the current step, or stop a running scrape and keep stories saved so far"},
    {"Training and datasets", "/dataset", "/datasets", "/dataset [list]", "List datasets, including unused ones left by deleted AIs"},
    {"Training and datasets", "/dataset", "", "/dataset info <n|name>", "Show a dataset's details and open its folder"},
    {"Training and datasets", "/dataset", "", "/dataset rename <n|name> <new name>", "Give a dataset a friendly name"},
    {"Training and datasets", "/dataset", "", "/dataset delete <n|name>", "Delete a dataset"},
    {"Training and datasets", "/dataset", "", "/dataset use <n|name> <custom AI>", "Attach an existing dataset to a custom AI"},

    {"Tasks", "/tasks", "", "/tasks", "List recurring tasks"},
    {"Tasks", "/task", "", "/task every 30m <prompt>", "Repeat a prompt on an interval"},
    {"Tasks", "/task", "", "/task at 09:00 <prompt>", "Run a prompt daily"},
    {"Tasks", "/task", "", "/task now <prompt>", "Queue a one-off task"},
    {"Tasks", "/task", "", "/task pause|resume|delete|run|results|revoke <n>", "Pause, resume, delete, run, show results, or revoke approvals"},
    {"Tasks", "/task", "", "/task edit <n> prompt <text> | every 30m | at 09:00", "Change a task's prompt or schedule"},
    {"Tasks", "/task", "", "/task progress <n> <file>", "Keep a progress file updated"},
    {"Tasks", "/task", "", "/task todo <n> <plan> [folder] [.ext]", "Do one to-do per run"},
    {"Tasks", "/task", "", "/task todo-edit <n> on|off", "Let the AI adjust the to-do list"},
    {"Tasks", "/task", "", "/task summary [h]", "Summarize what tasks did in the last hours"},
    {"Tasks", "/task", "", "/task review", "Approve or decline queued task actions"},
    {"Tasks", "/task", "", "/task background on|off", "Keep tasks running after the window is closed"},

    {"Files and backups", "/files", "", "/files [list]", "List folders chosen for file search"},
    {"Files and backups", "/files", "", "/files add <folder>", "Add a folder to file search"},
    {"Files and backups", "/files", "", "/files remove <n>", "Remove a search folder"},
    {"Files and backups", "/files", "", "/files <query>", "Search your own files"},
    {"Files and backups", "/files", "", "/files open <n>", "Open a file-search result"},
    {"Files and backups", "/upload", "/attach", "/upload [path]", "Attach an image or document to your next message"},
    {"Files and backups", "/upload", "", "/upload cancel", "Remove the current attachment"},
    {"Files and backups", "/code", "/edit", "/code [path]", "Open the code editor"},
    {"Files and backups", "/code", "", "/code open", "Pick a file to edit"},
    {"Files and backups", "/code", "", "/code save", "Save the open file"},
    {"Files and backups", "/code", "", "/code ask <change>", "Ask the AI to change the selected code"},
    {"Files and backups", "/code", "", "/code accept|reject", "Keep or discard the AI's code change"},
    {"Files and backups", "/code", "", "/code close", "Close the code editor"},
    {"Files and backups", "/backups", "/backup", "/backups [restore <n>]", "List or restore backed-up files"},
    {"Files and backups", "/permissions", "/permission", "/permissions", "Show file-action permissions"},
    {"Files and backups", "/permissions", "", "/permissions mkdir on|off", "Let the AI create folders without asking"},
    {"Files and backups", "/permissions", "", "/permissions grant <dir>", "Grant a directory and its subdirectories"},
    {"Files and backups", "/permissions", "", "/permissions revoke <n|dir|all>", "Remove a grant"},
    {"Files and backups", "/permissions", "", "/permissions log", "Show recent auto-approved actions"},

    {"Web, Brave, and PC actions", "/web", "", "/web <query>", "Search the web"},
    {"Web, Brave, and PC actions", "/web", "", "/web open [n]", "Open the search or a result"},
    {"Web, Brave, and PC actions", "/web", "", "/web engine <name>", "Choose the search engine"},
    {"Web, Brave, and PC actions", "/web", "", "/web browser <name>", "Choose the browser for links"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave [status]", "Show the Brave extension status"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave install", "Install the optional Brave extension"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave pair", "Pair DAN with the Brave extension"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave unpair", "Unpair the Brave extension"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave read", "Read the page open in Brave"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave click <element>", "Click an element on the Brave page"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave type <element> <text>", "Type into an element on the Brave page"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave select <element> <option>", "Choose an option on the Brave page"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave enter <element>", "Press Enter on an element"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave scroll up|down", "Scroll the Brave page"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave back", "Go back in Brave"},
    {"Web, Brave, and PC actions", "/brave", "", "/brave reload", "Reload the Brave page"},
    {"Web, Brave, and PC actions", "/click", "", "/click <target>", "Find something on screen and click it"},
    {"Web, Brave, and PC actions", "/rightclick", "", "/rightclick <target>", "Find something on screen and right-click it"},
    {"Web, Brave, and PC actions", "/doubleclick", "", "/doubleclick <target>", "Find something on screen and double-click it"},
    {"Web, Brave, and PC actions", "/tools", "", "/tools [on|off]", "Allow or block PC actions"},

    {"Media", "/draw", "/image", "/draw <text>", "Draw an image"},
    {"Media", "/draw", "", "/draw download", "Add image generation"},
    {"Media", "/draw", "", "/draw show|open", "Show or open the last image"},
    {"Media", "/draw", "", "/draw replace [n|link]", "Swap the image model"},
    {"Media", "/draw", "", "/draw revert", "Go back to the previous image model"},
    {"Media", "/video", "", "/video <text>", "Make a short video"},
    {"Media", "/video", "", "/video download", "Add video generation"},
    {"Media", "/video", "", "/video size [value]", "Show or set the clip size"},
    {"Media", "/video", "", "/video length [value]", "Show or set the clip length"},
    {"Media", "/video", "", "/video open", "Play the last video"},
    {"Media", "/sound", "/sfx /audio", "/sound <text>", "Make a sound effect"},
    {"Media", "/sound", "", "/sound download", "Add sound-effect generation"},
    {"Media", "/sound", "", "/sound play|open|stop", "Replay, open or stop the last sound"},
    {"Media", "/music", "", "/music <text>", "Make music"},
    {"Media", "/music", "", "/music download", "Add music generation"},
    {"Media", "/music", "", "/music play|open|stop", "Replay, open or stop the last music"},
    {"Media", "/media", "", "/media", "List generated images, videos and sounds"},
    {"Media", "/media", "", "/media open <images|videos|sounds> [file]", "Show or play generated media"},
    {"Media", "/media", "", "/media delete <images|videos|sounds|all> [file]", "Remove generated media"},
    {"Media", "/listen", "", "/listen [file]", "Speak your next message, or transcribe an audio file"},
    {"Media", "/speak", "", "/speak [text]", "Read the last reply or some text aloud"},
    {"Media", "/overlay", "", "/overlay on|off|always|hotkey", "Gaming overlay with microphone input"},
    {"Media", "/overlay", "", "/overlay text|circle|voice|silent", "Choose overlay text and spoken replies"},
    {"Media", "/overlay", "", "/overlay mute|unmute", "Mute or enable the overlay microphone"},
    {"Media", "/overlay", "", "/overlay fast", "Use Kokoro speech and small vision without changing chat or microphone models"},
    {"Media", "/voice", "", "/voice [on|off|download]", "Spoken replies and the voice add-on"},
    {"Media", "/voice", "", "/voice female|male|<n>", "Pick a speaking voice or voice model"},
    {"Media", "/voice", "", "/voice stop|unload", "Stop speaking or unload the voice model"},

    {"Skills and workflows", "/skill", "/skills", "/skill [list]", "List reusable skills"},
    {"Skills and workflows", "/skill", "", "/skill new <name> <instructions>", "Save a new skill"},
    {"Skills and workflows", "/skill", "", "/skill edit <name> [instructions]", "Change a skill"},
    {"Skills and workflows", "/skill", "", "/skill when <name> <words>", "Set when a skill is used"},
    {"Skills and workflows", "/skill", "", "/skill on|off <name>", "Enable or disable a skill"},
    {"Skills and workflows", "/skill", "", "/skill use <name>", "Always use a skill in this chat"},
    {"Skills and workflows", "/skill", "", "/skill auto", "Pick skills automatically"},
    {"Skills and workflows", "/skill", "", "/skill none", "Use no skills in this chat"},
    {"Skills and workflows", "/skill", "", "/skill show|open|delete <name>", "Show, open or delete a skill"},
    {"Skills and workflows", "/workflow", "/workflows", "/workflow [list]", "List saved workflows"},
    {"Skills and workflows", "/workflow", "", "/workflow <name>", "Run a saved workflow"},
    {"Skills and workflows", "/workflow", "", "/workflow new <name> <step> ;; <step>", "Create a workflow"},
    {"Skills and workflows", "/workflow", "", "/workflow show|edit|add|delete <name>", "Show, edit, extend or delete a workflow"},
    {"Skills and workflows", "/workflow", "", "/workflow stop", "Stop the rest of a running workflow"},
    {"Skills and workflows", "/workflow", "", "/workflow build", "Collect workflow steps from the input box"},

    {"Peers, split, and remote", "/peer", "/peers", "/peer [list]", "List linked DAN instances"},
    {"Peers, split, and remote", "/peer", "", "/peer tailscale|wired|off", "Link DAN instances that share an access code"},
    {"Peers, split, and remote", "/peer", "", "/peer code <code>", "Set the shared access code"},
    {"Peers, split, and remote", "/peer", "", "/peer newcode", "Generate a new access code"},
    {"Peers, split, and remote", "/peer", "", "/peer name <name>", "Name this DAN instance"},
    {"Peers, split, and remote", "/peer", "", "/peer find", "Look for peers on the link"},
    {"Peers, split, and remote", "/peer", "", "/peer add <address[:port]>", "Add a peer by address"},
    {"Peers, split, and remote", "/peer", "", "/peer remove <n>", "Forget a peer"},
    {"Peers, split, and remote", "/peer", "", "/peer ask <n|name> <message>", "Send a request to a peer"},
    {"Peers, split, and remote", "/peer", "", "/peer confirm", "Review a peer action waiting for confirmation"},
    {"Peers, split, and remote", "/split", "", "/split [work]", "Split work into subtasks run here and on peers"},
    {"Peers, split, and remote", "/split", "", "/split cancel", "Stop running subtasks"},
    {"Peers, split, and remote", "/remote", "", "/remote local|tailscale|off", "Browser access from another machine"},
    {"Peers, split, and remote", "/remote", "", "/remote key <key>", "Set your own remote access key"},
    {"Peers, split, and remote", "/remote", "", "/remote newkey", "Generate a new remote access key"},
    {"Peers, split, and remote", "/remote", "", "/remote history", "List recent remote sign-ins"},

    {"Appearance", "/foreground", "", "/foreground color <value>", "Change the green (name, #hex or r,g,b)"},
    {"Appearance", "/foreground", "", "/foreground font <name>", "Change the font"},
    {"Appearance", "/foreground", "", "/foreground reset", "Reset the foreground color and font"},
    {"Appearance", "/background", "", "/background color <value>", "Change the black"},
    {"Appearance", "/background", "", "/background reset", "Reset the background color"},
    {"Appearance", "/font", "", "/font size <n>", "Change the text size (12-48, default 26)"},
    {"Appearance", "/font", "", "/font reset", "Reset the text size"},
    {"Appearance", "/style", "", "/style [reset]", "Show or reset colors and font"},
    {"Appearance", "/theme", "", "/theme <idea>", "Restyle DAN creatively, such as /theme Mario"},
    {"Appearance", "/revert", "", "/revert [default]", "Go back to the previous or default look"},

    {"System", "/update", "", "/update [rollback]", "Install the latest version of this app"},
    {"System", "/background", "", "/background run on|off", "Keep tasks running after the window is closed"},
    {"System", "/background", "", "/background run hide", "Hide the window and keep running"},
    {"System", "/notify", "", "/notify on|off", "Desktop notifications when tasks finish"},
    {"System", "/quit", "/exit", "/quit", "Exit"},
};

static void add_name(std::vector<std::string> &out, const char *name) {
  if (!name || !*name) return;
  if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
}

const CommandHelp *command_help() { return kCommands; }

int command_help_count() { return (int)(sizeof kCommands / sizeof kCommands[0]); }

std::string help_text() {
  std::string o = "Commands, grouped by category. Type a command for details.\n";
  const char *cat = "";
  size_t width = 0;
  for (int i = 0; i < command_help_count(); i++) width = std::max(width, std::strlen(kCommands[i].usage));
  for (int i = 0; i < command_help_count(); i++) {
    const CommandHelp &c = kCommands[i];
    if (std::strcmp(cat, c.category) != 0) {
      cat = c.category;
      o += "\n";
      o += cat;
      o += "\n";
    }
    o += "  ";
    o += c.usage;
    for (size_t n = std::strlen(c.usage); n < width; n++) o += ' ';
    o += "  ";
    o += c.desc;
    if (c.aliases && *c.aliases) {
      o += " (also ";
      o += c.aliases;
      o += ")";
    }
    o += "\n";
  }
  o +=
      "\n"
      "Messages typed while the model is busy are queued. Ctrl+Enter runs one first and resumes the paused work after.\n"
      "Tab completes commands. Ctrl+Up/Down recalls earlier inputs. Ctrl+C copies the last reply.\n"
      "Drag over text to select it. Ctrl+C or right-click copies it, Ctrl+V or middle-click pastes.\n"
      "Scroll with the mouse wheel, Up/Down or PgUp/PgDn. Esc stops a reply. F11 toggles fullscreen.";
  return o;
}

bool command_known(const std::string &name) {
  for (const std::string &n : command_names())
    if (n == name) return true;
  return false;
}

std::vector<std::string> command_names() {
  std::vector<std::string> out;
  for (int i = 0; i < command_help_count(); i++) {
    add_name(out, kCommands[i].name);
    std::istringstream in(kCommands[i].aliases ? kCommands[i].aliases : "");
    std::string a;
    while (in >> a) {
      if (a[0] != '/') a = "/" + a;
      add_name(out, a.c_str());
    }
  }
  add_name(out, "/i");
  add_name(out, "/b");
  std::sort(out.begin(), out.end());
  return out;
}

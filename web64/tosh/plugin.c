/* the loadable-plugin side of tosh: build.sh puts the code of tosh.def in front of this */
#define ENTRY(name, usage, ...) \
  static char *name##_doc[] = { __VA_ARGS__, 0 }; \
  struct builtin name##_struct = { #name, name##_builtin, BUILTIN_ENABLED, name##_doc, usage, 0 };

ENTRY (show, "show file...", "Draw PNG or JPEG pictures. A file of - reads standard input.")
ENTRY (chart, "chart [file...]", "Draw a bar for each \"label number\" line.")
ENTRY (disks, "disks", "Draw how full each disk is.")
ENTRY (files, "files [-al1] [path...]", "List files with a drawn icon for each.")
ENTRY (tbar, "tbar -p | tbar percent cells hour|ok", "Draw a progress bar with a clock.")
ENTRY (ticon, "ticon install|upgrade|remove|download|build", "Draw a small icon.")
ENTRY (text, "text [-f font] [-s lines] [-c colour] words...", "Write large text in any font.")
ENTRY (draw, "draw [file...]", "Draw a picture described by lines of text.")
ENTRY (gfxreset, "gfxreset", "Give the text console its own font back.")

/* give the console its font back when the shell that loaded the plugin exits (not its subshells) */
static pid_t owner;
__attribute__((constructor)) static void loaded (void) { owner = getpid (); }
__attribute__((destructor)) static void unloading (void)
{
  extern int interactive_shell;
  if (interactive_shell && getpid () == owner)
    gfxreset_builtin (0);
}

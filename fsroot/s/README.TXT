s: is this directory (sys:s), assigned at boot. KoraCLI reads two files
from it at every start, if they are here:

  config.py   the settings, as config.save() writes them
  startup.py  your startup file: any Python, run in KoraCLI's namespace,
              so the wrappers, functions and variables it defines are
              there at the prompt

Neither comes with KoraOS, so installing KoraOS again leaves yours alone.
A startup.py, for instance:

  config.mode = "BAS"                  # start in BASIC mode,
  config.dialect = "BBC"               # in BBC BASIC
  config.keys["F9"] = ("Dir", "!ls\n") # F9 lists the directory
  config.font = "spleen-8x16"

  @kora.cmd.register
  def hi(*args):
      return "hello " + " ".join(args)

See KoraCLI's manual (docs/koracli.md), "Startup and configuration".

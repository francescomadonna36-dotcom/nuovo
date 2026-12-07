HEXA STUDIOS - ROB RUN asset integrity
=====================================

This build does not replace game assets. Skin Changer and Outfit Changer were
removed. ROB RUN's file integrity check rejected a modified bundle from the
old Skeleton model test. ESP Skeleton in the Players section remains available.

On startup, the launcher checks for backups left by the former test and
restores the original bundles before starting Steam. If this fails, close
ROB RUN and use Steam's Verify integrity of game files command. The launcher
does not continue when restoration fails.

The fast server transition recovery code remains in rr_game.c. In-game timing
has not been verified on every machine. Diagnostic logs are written under
%LOCALAPPDATA%\hexacfg\diagnostics.log.

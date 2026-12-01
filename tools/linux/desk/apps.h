// A window's app started again, for a saved layout whose window isn't open: the desktop entry that
// names the window's class (its StartupWMClass, or its file name), launched by Hyprland with gio so
// it outlives the desk. Never a command line read from a running process: those can hold secrets.
#pragma once

/** 1 if an app was started for windows of class [cls]. */
int apps_launch(const char *cls);

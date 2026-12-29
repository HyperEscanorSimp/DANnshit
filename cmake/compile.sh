#!/bin/sh
# Compiler launcher for the app. main.cpp is by far the slowest file, so its code is generated at link time on every core.
# This is a launcher and not a CMake flag because a new flag makes CMake recompile every file in the target.
case " $* " in
  *" "*/src/main.cpp" "*) exec "$@" -flto=auto ;;
esac
exec "$@"

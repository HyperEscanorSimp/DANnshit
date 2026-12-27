#pragma once
#include <string>

// Shows a desktop notification without blocking.
void notify_desktop(const std::string &title, const std::string &body);

// Marks this process as the DAN instance that runs in the background.
bool claim_instance(const std::string &data_dir);
void release_instance();
// Asks a running background instance to show its window. Returns whether one was found.
bool wake_instance(const std::string &data_dir);
// True once after another launch asked this instance to show itself.
bool wake_requested();

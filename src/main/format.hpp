#pragma once

// Create a fresh disk image. Returns 0 on success or -1 with errno set.
int format_disk(const char* path);

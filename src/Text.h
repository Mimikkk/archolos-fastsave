#pragma once
namespace Gothic_II_Addon {
  void SetText(void* zstring, const char* s, unsigned n);
  // LF, CR, tab or NUL (binary: only LF and NUL). There has to be one: the search does not end without it
  const char* FindSpecial(const char* p, bool binary);
}

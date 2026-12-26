#pragma once

#include "aurora_commands.hpp"

#include <dolphin/gx/GXCommandList.h>

namespace aurora::starlet_backend {

// Passes what one Aurora command names to visitor.array(slot, data, size), .texture(map, data, width, height, format,
// mips) or .palette(data, size).
template <typename Visitor>
void visit_named_memory(std::uint16_t id, const std::uint8_t* payload, Visitor&& visitor) {
  if (id >= commands::arraybase && id <= (commands::arraybase | 0x0f)) {
    visitor.array(id - commands::arraybase, host_pointer(be64(payload)), be32(payload + 8));
  } else if (id == commands::load_texobj) {
    visitor.texture(payload[0], host_pointer(be64(payload + 1)), be32(payload + 9), be32(payload + 13), be32(payload + 17),
                    payload[25] != 0);
  } else if (id == commands::load_tlut) {
    visitor.palette(host_pointer(be64(payload + 1)), std::size_t{be16(payload + 13)} * 2);
  }
}

// The memory a display list names before its first draw. J3D sets a shape's arrays in one list and draws from others.
template <typename Visitor>
void visit_display_list(const std::uint8_t* list, std::size_t size, Visitor&& visitor) {
  std::size_t at = 0;
  while (at < size) {
    const auto* command = list + at;
    const auto left = size - at;
    std::size_t length = 1;
    switch (command[0]) {
    case 0x00: break;
    case 0x08: length = 6; break;
    case 0x10:
      if (left < 5) return;
      length = 5 + 4 * (std::size_t{be16(command + 1)} % 16 + 1);
      break;
    case 0x20: case 0x28: case 0x30: case 0x38: case 0x61: length = 5; break;
    case GX_AURORA: {
      if (left < 3) return;
      const auto id = be16(command + 1);
      std::size_t payload = 0;
      if (id >= commands::arraybase && id <= (commands::arraybase | 0x0f)) {
        payload = commands::arraybase_payload;
      } else if (!commands::find_fixed(id, payload)) {
        return;
      }
      length = 3 + payload;
      if (left < length) return;
      visit_named_memory(id, command + 3, visitor);
      break;
    }
    default: return;
    }
    if (left < length) return;
    at += length;
  }
}

} // namespace aurora::starlet_backend

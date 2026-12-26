#pragma once
#include "kamite/caption_spatial.h"
#include <optional>
namespace kamite::caption_adx {
// ADXF_GetFileInfo (0x324640): partition descriptor, entry count,
// base LSN, and rounded sector lengths. The table is indexed by partition ID.
inline std::optional<uint32_t> resolve(const uint8_t *ram, uint32_t partition, uint32_t file) {
  using caption_spatial::read;
  uint32_t desc=0, count=0, base=0;
  uint8_t mode=0;
  if(partition>=256 || file>=4096 || !read(ram,0x3eb308+4*partition,desc) || !desc ||
     !read(ram,desc+8,count) || file>=count || !read(ram,desc+0xf,mode) ||
     !read(ram,desc+0x114,base)) return {};
  uint64_t sectors=0;
  if(mode==1) {
    uint32_t size=0;
    for(uint32_t i=0;i<=file;++i) {
      if(!read(ram,desc+0x118+4*i,size)) return {};
      sectors+=(uint64_t(size)+2047)/2048;
    }
  } else {
    uint16_t size=0;
    for(uint32_t i=0;i<=file;++i) {
      if(!read(ram,desc+0x118+2*i,size)) return {};
      sectors+=size;
    }
  }
  if(uint64_t(base)+sectors>0xffffffffu) return {};
  return uint32_t(base+sectors);
}
}

package memcpy

import beethoven._
import chisel3._

/** One transfer of `length` bytes (a multiple of 64): op 0 read `src`,
  * 1 write `dst`, 2 copy `src` -> `dst`. */
class MemCpyCmd extends AccelCommand("memop") {
  val src    = UInt(64.W)
  val dst    = UInt(64.W)
  val length = UInt(32.W)
  val op     = UInt(2.W)
}

class MemCpyResp extends AccelResponse("memop_t") {
  val cycles   = UInt(32.W)
  val checksum = UInt(32.W)
}

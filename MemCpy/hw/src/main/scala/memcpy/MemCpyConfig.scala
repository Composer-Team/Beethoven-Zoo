package memcpy

import beethoven._
import beethoven.Generation.CppGeneration

/** `MemCpy` benchmark: N cores, each a `memcpy_kernel` behind a thin Verilog
  * wrapper with one 64-byte read and one 64-byte write channel. Legacy's
  * default outstanding-transaction limit is kept (no maxInFlightTxs), as the
  * evaluation plan's baseline requires. Core count from MEMCPY_NCORES.
  */
class MemCpyConfig extends AcceleratorConfig({
  val nCores = sys.env.get("MEMCPY_NCORES").map(_.toInt).getOrElse(1)

  CppGeneration.addPreprocessorDefinition(Seq(("MEMCPY_NCORES", nCores)))

  val verilogDir = os.pwd / "hw" / "src" / "main" / "verilog"

  List(
    AcceleratorSystemConfig(
      nCores = nCores,
      name = "MemCpyCore",
      moduleConstructor = new BlackboxBuilderCustom(
        Seq(BeethovenIOInterface(new MemCpyCmd, new MemCpyResp)),
        sourcePath = verilogDir,
        externalDependencies = Some(Seq(verilogDir / "memcpy_kernel.v"))
      ),
      memoryChannelConfig = List(
        ReadChannelConfig("rd", dataBytes = 64),
        WriteChannelConfig("wr", dataBytes = 64)
      )
    )
  )
})

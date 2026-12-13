package bitnet

import beethoven._
import beethoven.Generation.CppGeneration

class BitNetConfig extends AcceleratorConfig({
  val nCores   = sys.env.get("BITNET_NCORES").map(_.toInt).getOrElse(1)
  val packMode = sys.env.get("BITNET_PACK_MODE").map(_.toInt).getOrElse(0)
  val maxCols  = 8192

  CppGeneration.addPreprocessorDefinition(
    Seq(
      ("BITNET_NCORES", nCores),
      ("BITNET_PACK_MODE", packMode),
      ("BITNET_MAX_COLS", maxCols)
    )
  )

  val verilogDir = os.pwd / "hw" / "src" / "main" / "verilog"

  List(
    AcceleratorSystemConfig(
      nCores = nCores,
      name = "BitNetCore",
      moduleConstructor = new BlackboxBuilderCustom(
        Seq(
          BeethovenIOInterface(new BitNetExecCmd, EmptyAccelResponse())
        ),
        sourcePath = verilogDir,
        externalDependencies = Some(
          Seq(
            verilogDir / "bitnet_unpack.sv",
            verilogDir / "bitnet_adder_tree.sv",
            verilogDir / "bitnet_gemv_core.sv"
          )
        ),
        verilogMacroParams = Map(
          "PACK_MODE" -> packMode,
          "MAX_COLS" -> maxCols
        )
      ),
      memoryChannelConfig = List(
        ReadChannelConfig("act_in", dataBytes = 16),
        ReadChannelConfig("wgt_in", dataBytes = 16),
        WriteChannelConfig("out_vec", dataBytes = 4)
      )
    )
  )
})

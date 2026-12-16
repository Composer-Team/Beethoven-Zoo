package latency

import beethoven._
import beethoven.Generation.CppGeneration

/** `Latency` benchmark: N independent cores, each a `latency_kernel` behind a
  * thin Verilog wrapper. Core count comes from LATENCY_NCORES (default 1),
  * like BitNet-b158 and SHAKE256, so one project builds every size.
  */
class LatencyConfig extends AcceleratorConfig({
  val nCores = sys.env.get("LATENCY_NCORES").map(_.toInt).getOrElse(1)

  CppGeneration.addPreprocessorDefinition(Seq(("LATENCY_NCORES", nCores)))

  val verilogDir = os.pwd / "hw" / "src" / "main" / "verilog"

  List(
    AcceleratorSystemConfig(
      nCores = nCores,
      name = "LatencyCore",
      moduleConstructor = new BlackboxBuilderCustom(
        Seq(BeethovenIOInterface(new LatencyCmd, EmptyAccelResponse())),
        sourcePath = verilogDir,
        externalDependencies = Some(Seq(verilogDir / "latency_kernel.v"))
      ),
      memoryChannelConfig = List()
    )
  )
})

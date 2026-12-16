package design.A3

import beethoven._
import beethoven.common._
import beethoven.Generation.CppGeneration

class A3Config extends AcceleratorConfig({
  // Core count and divider pipelining from the environment, like BitNet-b158
  // and SHAKE256, so one project builds every size. The ISPASS 2025 AWS F1
  // configuration (A3ConfigAWS250) is A3_NCORES=23 A3_DIV_LATENCY=8.
  val numCores = sys.env.get("A3_NCORES").map(_.toInt).getOrElse(1)
  val divLatency = sys.env.get("A3_DIV_LATENCY").map(_.toInt).getOrElse(1)
  val params = A3Params(
    n = 320,
    d = 64,
    i = 4,
    f = 4,
    LATENCY_BEFORE_DIV = divLatency,
    LATENCY_AFTER_DIV = divLatency
  )

  CppGeneration.addUserCppDefinition(
    Seq(
      ("uint16_t", "n", params.n),
      ("uint16_t", "d", params.d),
      ("uint32_t", "NUM_CORES", numCores),
      ("uint32_t", "N", params.n),
      ("uint32_t", "D", params.d)
    )
  )

  List(
    AcceleratorSystemConfig(
      name = "A3",
      nCores = numCores,
      moduleConstructor = ModuleBuilder(p => new A3Core()(p, params)),
      memoryChannelConfig = List(
        ReadChannelConfig(
          name = "ReadChannel",
          dataBytes = params.d * params.INPUT_WIDTH_TOTAL / 8
        ),
        WriteChannelConfig(
          name = "WriteChannel",
          dataBytes = pow2ByteAlign(params.OUTPUT_WIDTH_TOTAL) / 8
        ),
        ScratchpadConfig(
          name = "KeysScratchpad",
          dataWidthBits = params.SCRATCHPAD_DATA_WIDTH,
          nDatas = params.n,
          latency = params.SCRATCHPAD_LATENCY,
          nPorts = 1
        ),
        ScratchpadConfig(
          name = "ValuesScratchpad",
          dataWidthBits = params.SCRATCHPAD_DATA_WIDTH,
          nDatas = params.n,
          latency = params.SCRATCHPAD_LATENCY,
          nPorts = 1
        )
      )
    )
  )
})

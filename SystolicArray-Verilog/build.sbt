
// See README.md for license details.

ThisBuild / scalaVersion := "2.13.16"
ThisBuild / version := "0.0.0"

val chiselVersion = "7.1.0"

// f2-eval: build against the sibling Beethoven-Hardware checkout (F2 fixes not yet published).
lazy val beethovenHardware = ProjectRef(file("../../Beethoven-Hardware"), "beethoven")

lazy val root = {
  (project in file("."))
    .dependsOn(beethovenHardware)
    .settings(
      name := "systolic_array_verilog",
      // Redirect sbt's compile cache out of the way so target/ is mostly
      // Beethoven outputs (binding/, simulation/ | synthesis/, .cache/)
      // plus a single hidden target/.sbt/ sibling holding sbt's bookkeeping
      // (scala-2.13, streams, bg-jobs, etc.). The meta-build's own target
      // (vector_add/project/target/) is left as-is — small, sbt-managed.
      target := baseDirectory.value / "target" / ".sbt",
      Compile / unmanagedSourceDirectories := Seq(baseDirectory.value / "hw"),
      Compile / unmanagedSources / excludeFilter := HiddenFileFilter || "*Solution.scala",
      Test / unmanagedSourceDirectories := Seq.empty,
      Compile / mainClass := Some("beethoven.cli.Run"),
      libraryDependencies += "org.chipsalliance" %% "chisel" % chiselVersion,
      // we're currently hosting a maven server on an AWS instance, prior to official release on a global repository
      resolvers += ("reposilite-repository-releases" at "http://54.165.244.214:8080/releases").withAllowInsecureProtocol(true),
      addCompilerPlugin("org.chipsalliance" % "chisel-plugin" % chiselVersion cross CrossVersion.full),
    )
}

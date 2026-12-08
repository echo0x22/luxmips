// Laptop tools: the same protocol code as the app, driven from the command line, for tests against
// the real projector (synthetic H.264/AAC instead of a phone screen).
plugins {
    id("org.jetbrains.kotlin.jvm")
    application
}

kotlin {
    jvmToolchain(17)
}

dependencies {
    implementation(project(":proto"))
}

application {
    mainClass.set("org.luxmips.link.tools.MainKt")
    applicationName = "luxlink-tool"
}

tasks.named<JavaExec>("run") {
    workingDir = rootProject.projectDir
    standardInput = System.`in`
}

package com.luxmips.spd.build;

import org.teavm.diagnostics.Problem;
import org.teavm.diagnostics.ProblemSeverity;
import org.teavm.tooling.ConsoleTeaVMToolLog;
import org.teavm.tooling.TeaVMProblemRenderer;
import org.teavm.tooling.TeaVMTargetType;
import org.teavm.tooling.TeaVMTool;
import org.teavm.vm.TeaVMOptimizationLevel;

import java.io.File;
import java.net.URL;
import java.net.URLClassLoader;
import java.util.ArrayList;
import java.util.List;

/** Runs TeaVM's C backend on the game (instead of TeaVM's Gradle plugin) so that the compiler
 *  itself can carry our fixes (../patches/teavm-*.patch, compiled ahead of teavm-core on this
 *  program's class path).
 *  args: OUTDIR MAINCLASS MIN_HEAP_MB MAX_HEAP_MB OBFUSCATE(0/1) CLASSPATH(colon-separated) */
public final class LuxBuild {
	public static void main(String[] args) throws Exception {
		File out = new File(args[0]);
		List<File> cp = new ArrayList<>();
		List<URL> urls = new ArrayList<>();
		for (String p : args[5].split(File.pathSeparator)) {
			if (p.isEmpty()) continue;
			File f = new File(p);
			cp.add(f);
			urls.add(f.toURI().toURL());
		}
		TeaVMTool tool = new TeaVMTool();
		tool.setLog(new ConsoleTeaVMToolLog(false));
		tool.setTargetType(TeaVMTargetType.C);
		tool.setMainClass(args[1]);
		tool.setTargetDirectory(out);
		tool.setClassPath(cp);
		tool.setClassLoader(new URLClassLoader(urls.toArray(new URL[0]), LuxBuild.class.getClassLoader()));
		tool.setMinHeapSize(Integer.parseInt(args[2]) * 1024 * 1024);
		tool.setMaxHeapSize(Integer.parseInt(args[3]) * 1024 * 1024);
		tool.setObfuscated("1".equals(args[4]));
		tool.setOptimizationLevel(TeaVMOptimizationLevel.ADVANCED);
		tool.setIncremental(false);
		tool.setDebugInformationGenerated(false);
		long t0 = System.currentTimeMillis();
		tool.generate();
		TeaVMProblemRenderer.describeProblems(tool.getDependencyInfo().getCallGraph(), tool.getProblemProvider(), tool.getLog());
		boolean severe = false;
		for (Problem p : tool.getProblemProvider().getSevereProblems()) severe |= p.getSeverity() == ProblemSeverity.ERROR;
		System.out.println("luxspd: TeaVM C generation " + (severe ? "FAILED" : "done") + " in "
				+ (System.currentTimeMillis() - t0) / 1000 + " s -> " + out);
		System.exit(severe ? 1 : 0);
	}
}

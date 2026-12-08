package com.luxmips.spd.teavm;

import org.teavm.extension.spi.substitution.SimpleSubstitutionPolicy;
import org.teavm.extension.spi.substitution.SubstitutionSink;

import java.util.function.Predicate;

/** Compile time (TeaVM plugin): libGDX classes are replaced by "emu" versions where one exists:
 *  com.badlogic.gdx.X.Y -> emu.com.badlogic.gdx.X.TY (gdx-teavm's convention), FreeType ->
 *  emu.c...FreeType (gdx-teavm's C binding), gdx-controllers -> emu.lux... (our evdev pads). */
public class LuxSubstitutionPolicy extends SimpleSubstitutionPolicy {
	@Override
	public void contribute(SubstitutionSink sink) {
		Predicate<String> controllers = inPackage("com.badlogic.gdx.controllers", true);
		Predicate<String> freetype = inPackage("com.badlogic.gdx.graphics.g2d.freetype", true);
		Predicate<String> gdx = inPackage("com.badlogic.gdx", true).and(controllers.or(freetype).negate());
		sink.selectClasses(controllers).packagePrefix("emu.lux");
		sink.selectClasses(freetype).packagePrefix("emu.c");
		sink.selectClasses(gdx).packagePrefix("emu").simpleNamePrefix("T");
	}
}

package com.luxmips.spd.teavm;

import org.teavm.extension.spi.reflection.SimpleReflectionPolicy;

/** Compile time (TeaVM plugin): what SPD does by reflection must exist in the native program.
 *  Saves (Bundle) name every stored object's class and create it again with Class.forName and
 *  the no-argument constructor; scenes and windows are created from their Class the same way. */
public class LuxReflectionPolicy extends SimpleReflectionPolicy {
	@Override
	protected void setup() {
		selectClasses(c -> c.name().startsWith("com.shatteredpixel.") || c.name().startsWith("com.watabou."))
				.foundByName()
				.reflectableMethods(m -> m.name().equals("<init>") && m.parameters().isEmpty());
	}
}

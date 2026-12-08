package com.luxmips.spd.teavm;

import org.teavm.model.BasicBlock;
import org.teavm.model.ClassHolder;
import org.teavm.model.ClassHolderTransformer;
import org.teavm.model.ClassHolderTransformerContext;
import org.teavm.model.Instruction;
import org.teavm.model.MethodHolder;
import org.teavm.model.MethodReference;
import org.teavm.model.Program;
import org.teavm.model.ValueType;
import org.teavm.model.instructions.InvocationType;
import org.teavm.model.instructions.InvokeInstruction;
import org.teavm.vm.spi.TeaVMHost;
import org.teavm.vm.spi.TeaVMPlugin;

/** Compile time (TeaVM plugin): calls rewritten in the program before TeaVM compiles it.
 *  - JDK methods that SPD/libGDX call but TeaVM's C target lacks go to static replacements in
 *    com.luxmips.spd.LuxCompat (the receiver becomes the first argument);
 *  - GameScene.destroy() does not wait for SPD's actor thread itself (LuxApplication waits
 *    before a scene switch instead). Waiting there made destroy() a coroutine, and with it every
 *    destroy() and update() of the whole scene graph (virtual calls): slow C, and TeaVM's
 *    coroutine lowering miscompiles some of those methods. */
public class LuxPlugin implements TeaVMPlugin {
	private static final String COMPAT = "com.luxmips.spd.LuxCompat";

	@Override
	public void install(TeaVMHost host) {
		host.add(new ClassHolderTransformer() {
			@Override
			public void transformClass(ClassHolder cls, ClassHolderTransformerContext context) {
				if (cls.getName().startsWith("org.teavm.") || cls.getName().equals(COMPAT)) return;
				for (MethodHolder m : cls.getMethods()) {
					Program p = m.getProgram();
					if (p == null) continue;
					for (int i = 0; i < p.basicBlockCount(); i++) {
						BasicBlock b = p.basicBlockAt(i);
						for (Instruction insn : b) {
							if (insn instanceof InvokeInstruction) redirect(cls.getName(), m.getName(), (InvokeInstruction) insn);
						}
					}
				}
			}
		});
	}

	private static final String GAME_SCENE = "com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene";

	private static void redirect(String inClass, String inMethod, InvokeInstruction inv) {
		MethodReference r = inv.getMethod();
		String owner = r.getClassName(), name = r.getName();
		if (owner.equals("com.luxmips.spd.LuxBuffers")) {
			inv.setMethod(new MethodReference("java.nio.LuxNativeBuffers", r.getDescriptor()));
		} else if (inClass.equals(GAME_SCENE) && inMethod.equals("destroy") && owner.equals(GAME_SCENE)
				&& name.equals("waitForActorThread")) {
			toStatic(inv, new MethodReference(COMPAT, "actorThreadIdle", ValueType.object(GAME_SCENE),
					ValueType.INTEGER, ValueType.BOOLEAN, ValueType.BOOLEAN));
		} else if (owner.equals("java.lang.Runtime") && name.equals("availableProcessors")) {
			toStatic(inv, new MethodReference(COMPAT, "availableProcessors", ValueType.object("java.lang.Runtime"), ValueType.INTEGER));
		} else if (owner.equals("java.lang.System") && name.equals("exit")) {
			inv.setMethod(new MethodReference(COMPAT, "exit", ValueType.INTEGER, ValueType.VOID));
		} else if (owner.equals("java.lang.Thread") && name.equals("setPriority")) {
			toStatic(inv, new MethodReference(COMPAT, "setPriority", ValueType.object("java.lang.Thread"), ValueType.INTEGER, ValueType.VOID));
		}
	}

	private static void toStatic(InvokeInstruction inv, MethodReference target) {
		if (inv.getInstance() == null) { inv.setMethod(target); return; }
		org.teavm.model.Variable[] args = new org.teavm.model.Variable[inv.getArguments().size() + 1];
		args[0] = inv.getInstance();
		for (int i = 0; i < inv.getArguments().size(); i++) args[i + 1] = inv.getArguments().get(i);
		inv.setInstance(null);
		inv.setType(InvocationType.SPECIAL);
		inv.setMethod(target);
		inv.setArguments(args);
	}
}

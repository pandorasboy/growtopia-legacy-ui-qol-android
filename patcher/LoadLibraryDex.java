package org.gtmodloader.sloppatcher.classic562;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;
import org.jf.dexlib2.Opcode;
import org.jf.dexlib2.Opcodes;
import org.jf.dexlib2.builder.MutableMethodImplementation;
import org.jf.dexlib2.builder.instruction.BuilderInstruction10x;
import org.jf.dexlib2.builder.instruction.BuilderInstruction11x;
import org.jf.dexlib2.builder.instruction.BuilderInstruction21c;
import org.jf.dexlib2.builder.instruction.BuilderInstruction21t;
import org.jf.dexlib2.builder.instruction.BuilderInstruction35c;
import org.jf.dexlib2.dexbacked.DexBackedDexFile;
import org.jf.dexlib2.iface.ClassDef;
import org.jf.dexlib2.iface.Field;
import org.jf.dexlib2.iface.Method;
import org.jf.dexlib2.iface.instruction.Instruction;
import org.jf.dexlib2.iface.instruction.ReferenceInstruction;
import org.jf.dexlib2.iface.reference.FieldReference;
import org.jf.dexlib2.iface.reference.MethodReference;
import org.jf.dexlib2.immutable.ImmutableClassDef;
import org.jf.dexlib2.immutable.ImmutableField;
import org.jf.dexlib2.immutable.ImmutableMethod;
import org.jf.dexlib2.immutable.reference.ImmutableFieldReference;
import org.jf.dexlib2.immutable.reference.ImmutableMethodReference;
import org.jf.dexlib2.immutable.reference.ImmutableStringReference;
import org.jf.dexlib2.writer.io.MemoryDataStore;
import org.jf.dexlib2.writer.pool.DexPool;

final class LoadLibraryDex {
    private static final String MAIN = "Lcom/rtsoft/growtopia/Main;";
    private static final String SHARED_ACTIVITY = "Lcom/rtsoft/growtopia/SharedActivity;";
    private static final String HIDE_TOAST = "classic562HideUnavailableVideoToast";
    private static final ImmutableFieldReference TOAST_FLAG =
            new ImmutableFieldReference(SHARED_ACTIVITY, HIDE_TOAST, "Z");
    private static final ImmutableMethodReference EQUALS = new ImmutableMethodReference(
            "Ljava/lang/String;", "equals", List.of("Ljava/lang/Object;"), "Z");
    private static final ImmutableMethodReference LOAD_LIBRARY = new ImmutableMethodReference(
            "Ljava/lang/System;", "loadLibrary", List.of("Ljava/lang/String;"), "V");

    static boolean hasLibrary(byte[] input, String library) throws IOException {
        var dex = DexBackedDexFile.fromInputStream(Opcodes.forApi(32), new ByteArrayInputStream(input));
        for (ClassDef type : dex.getClasses()) {
            if (!MAIN.equals(type.getType())) continue;
            for (Method method : type.getMethods()) {
                if (!method.getName().equals("onCreate") || method.getImplementation() == null) continue;
                boolean previousWasLibrary = false;
                for (Instruction instruction : method.getImplementation().getInstructions()) {
                    if (instruction instanceof ReferenceInstruction) {
                        var reference = ((ReferenceInstruction) instruction).getReference();
                        if (previousWasLibrary && LOAD_LIBRARY.equals(reference)) return true;
                        previousWasLibrary = new ImmutableStringReference(library).equals(reference);
                    } else {
                        previousWasLibrary = false;
                    }
                }
            }
        }
        return false;
    }

    static byte[] addLibrary(byte[] input, String library) throws IOException {
        var dex = DexBackedDexFile.fromInputStream(
                Opcodes.forApi(32), new ByteArrayInputStream(input));
        var output = new DexPool(dex.getOpcodes());
        int count = 0;
        int toastCount = 0;
        for (ClassDef type : dex.getClasses()) {
            boolean main = type.getType().equals(MAIN);
            boolean shared = type.getType().equals(SHARED_ACTIVITY);
            if (!main && !shared) {
                output.internClass(type);
                continue;
            }
            ArrayList<Method> methods = new ArrayList<>();
            for (Method method : type.getMethods()) {
                if (main && method.getName().equals("onCreate") &&
                        method.getParameterTypes().equals(List.of("Landroid/os/Bundle;"))) {
                    methods.add(addAfterGameLoad(method, library));
                    count++;
                } else if (shared && method.getName().equals("makeToastUI") &&
                        method.getParameterTypes().equals(List.of("Ljava/lang/String;"))) {
                    methods.add(filterUnavailableVideoToast(method));
                    toastCount++;
                } else {
                    methods.add(method);
                }
            }
            ArrayList<Field> fields = new ArrayList<>();
            type.getFields().forEach(fields::add);
            if (shared) {
                fields.add(new ImmutableField(SHARED_ACTIVITY, HIDE_TOAST, "Z", 0x4a,
                        null, java.util.Set.of(), java.util.Set.of()));
            }
            output.internClass(new ImmutableClassDef(type.getType(), type.getAccessFlags(),
                    type.getSuperclass(), type.getInterfaces(), type.getSourceFile(),
                    type.getAnnotations(), fields, methods));
        }
        if (count != 1) throw new IOException("Expected one verified 5.62 activity loader.");
        if (toastCount != 1) throw new IOException("Expected one verified 5.62 toast method.");
        try (var store = new Store()) {
            output.writeTo(store.data);
            return store.data.getData();
        }
    }

    private static Method addAfterGameLoad(Method method, String library) throws IOException {
        var implementation = new MutableMethodImplementation(method.getImplementation());
        List<? extends Instruction> code = implementation.getInstructions();
        for (int i = 2; i < code.size(); ++i) {
            if (!references(code.get(i), "nativeInitActivity", Opcode.INVOKE_STATIC) ||
                    !references(code.get(i - 1), "loadLibrary", Opcode.INVOKE_STATIC) ||
                    !references(code.get(i - 2), "dllname", Opcode.SGET_OBJECT)) {
                continue;
            }
            implementation.addInstruction(i, new BuilderInstruction21c(
                    Opcode.CONST_STRING, 0, new ImmutableStringReference(library)));
            implementation.addInstruction(i + 1, new BuilderInstruction35c(
                    Opcode.INVOKE_STATIC, 1, 0, 0, 0, 0, 0, LOAD_LIBRARY));
            return new ImmutableMethod(method.getDefiningClass(), method.getName(),
                    method.getParameters(), method.getReturnType(), method.getAccessFlags(),
                    method.getAnnotations(), method.getHiddenApiRestrictions(), implementation);
        }
        throw new IOException("5.62 native loader sequence did not match.");
    }

    private static Method filterUnavailableVideoToast(Method method) throws IOException {
        var implementation = new MutableMethodImplementation(method.getImplementation());
        int message = implementation.getRegisterCount() - 1;
        if (message < 2 || message > 15 || implementation.getInstructions().isEmpty()) {
            throw new IOException("5.62 toast registers did not match.");
        }
        var original = implementation.newLabelForIndex(0);
        implementation.addInstruction(0, new BuilderInstruction21c(Opcode.SGET_BOOLEAN, 0, TOAST_FLAG));
        implementation.addInstruction(1, new BuilderInstruction21t(Opcode.IF_EQZ, 0, original));
        implementation.addInstruction(2, new BuilderInstruction21c(Opcode.CONST_STRING, 0,
                new ImmutableStringReference("No video content is available for your device.")));
        implementation.addInstruction(3, new BuilderInstruction35c(Opcode.INVOKE_VIRTUAL,
                2, 0, message, 0, 0, 0, EQUALS));
        implementation.addInstruction(4, new BuilderInstruction11x(Opcode.MOVE_RESULT, 0));
        implementation.addInstruction(5, new BuilderInstruction21t(Opcode.IF_EQZ, 0, original));
        implementation.addInstruction(6, new BuilderInstruction10x(Opcode.RETURN_VOID));
        return new ImmutableMethod(method.getDefiningClass(), method.getName(),
                method.getParameters(), method.getReturnType(), method.getAccessFlags(),
                method.getAnnotations(), method.getHiddenApiRestrictions(), implementation);
    }

    private static boolean references(Instruction instruction, String name, Opcode opcode) {
        if (instruction.getOpcode() != opcode || !(instruction instanceof ReferenceInstruction)) {
            return false;
        }
        var reference = ((ReferenceInstruction) instruction).getReference();
        if (reference instanceof MethodReference) {
            return ((MethodReference) reference).getName().equals(name);
        }
        return reference instanceof FieldReference && ((FieldReference) reference).getName().equals(name);
    }

    private static final class Store implements AutoCloseable {
        final MemoryDataStore data = new MemoryDataStore();
        @Override public void close() throws IOException { data.close(); }
    }
}

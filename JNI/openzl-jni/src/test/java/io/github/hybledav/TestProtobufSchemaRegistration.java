package io.github.hybledav;

import com.google.protobuf.AnyProto;
import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.DescriptorProtos.FileDescriptorProto;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;

import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class TestProtobufSchemaRegistration {
    @Test
    void importsRuntimeOptionsWithoutRedefiningTheNativeDescriptor() throws Exception {
        var builtin = DescriptorProtos.getDescriptor();
        var options = FileDescriptorProto.newBuilder().setName("registration_annotations.proto")
                .setSyntax("proto2").setPackage("registration_annotations").addDependency(builtin.getName())
                .addExtension(DescriptorProtos.FieldDescriptorProto.newBuilder()
                        .setName("label").setExtendee(".google.protobuf.MethodOptions")
                        .setNumber(51981).setType(Type.TYPE_STRING)).build();
        var imported = Descriptors.FileDescriptor.buildFrom(options, new Descriptors.FileDescriptor[]{builtin});
        var service = FileDescriptorProto.newBuilder().setName("registration_service.proto")
                .addDependency(options.getName()).build();
        var root = Descriptors.FileDescriptor.buildFrom(service, new Descriptors.FileDescriptor[]{imported});
        // Also detect a redundant import when the Java and native definitions happen to match.
        assertEquals(List.of(service, options), OpenZLProtobuf.buildDescriptorSet(root).getFileList());
        OpenZLProtobuf.registerSchema(root);
        OpenZLProtobuf.registerSchema(imported);
    }

    @Test
    void validatesCallerSuppliedDescriptorProtoEvenWhenImported() throws Exception {
        var builtin = DescriptorProtos.getDescriptor();
        var changed = builtin.toProto().toBuilder()
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("RegistrationConflict"))
                .build();
        var impostor = Descriptors.FileDescriptor.buildFrom(changed, new Descriptors.FileDescriptor[0]);
        var file = FileDescriptorProto.newBuilder().setName("registration_impostor.proto")
                .addDependency(builtin.getName()).build();
        var bad = Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[]{impostor});
        assertConflict(() -> OpenZLProtobuf.registerSchema(bad), builtin.getName());
        assertConflict(() -> OpenZLProtobuf.registerSchema(impostor), builtin.getName());
        assertConflict(() -> OpenZLProtobuf.registerSchema(bundle(changed)), builtin.getName());
    }

    @Test
    void acceptsEquivalentDescriptorsAndRejectsSameNameWithDifferentFields() throws Exception {
        var original = eventFile("events.proto", "registration_events", Type.TYPE_INT32);
        var type = descriptor(original);
        OpenZLProtobuf.registerSchema(type);
        OpenZLProtobuf.registerSchema(descriptor(original));
        byte[] wire = DynamicMessage.newBuilder(type).setField(type.findFieldByNumber(1), 42).build().toByteArray();
        byte[] json = OpenZLProtobuf.convert(wire, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.JSON, type);
        var equivalent = original.toBuilder().setSourceCodeInfo(DescriptorProtos.SourceCodeInfo.newBuilder()
                .addLocation(DescriptorProtos.SourceCodeInfo.Location.newBuilder().setLeadingComments("Comment")));
        equivalent.getMessageTypeBuilder(0).getFieldBuilder(0).setJsonName("eventId");
        OpenZLProtobuf.registerSchema(bundle(equivalent.build(), original));

        var conflict = eventFile("events.proto", "registration_events", Type.TYPE_STRING);
        assertConflict(() -> OpenZLProtobuf.registerSchema(descriptor(conflict)), "events.proto");
        assertConflict(() -> OpenZLProtobuf.registerSchema(bundle(conflict)), "events.proto");
        assertDoesNotThrow(() -> OpenZLProtobuf.registerSchema(bundle(original)));
        assertArrayEquals(json, OpenZLProtobuf.convert(
                wire, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.JSON, type));
    }

    @Test
    void resolvesTheRuntimeDescriptorAsARootUsingTheNativeSchema() {
        var type = FileDescriptorProto.getDescriptor();
        OpenZLProtobuf.registerSchema(DescriptorProtos.getDescriptor());
        var wire = FileDescriptorProto.newBuilder().setName("registration_root.proto").build().toByteArray();
        assertArrayEquals(wire, OpenZLProtobuf.convert(
                wire, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.PROTO, type));
    }

    @Test
    void acceptsAnEquivalentSerializedGeneratedFile() {
        OpenZLProtobuf.registerSchema(bundle(AnyProto.getDescriptor().toProto()));
    }

    @Test
    void rejectsAnotherFileClaimingAGeneratedType() {
        var generated = DescriptorProtos.getDescriptor();
        // Exercise the conflict after descriptor.proto has already been resolved as an import.
        var importer = FileDescriptorProto.newBuilder().setName("registration_builtin_import.proto")
                .addDependency(generated.getName()).build();
        OpenZLProtobuf.registerSchema(bundle(importer));
        var addition = eventFile("registration_generated_package.proto", generated.getPackage(), Type.TYPE_INT32)
                .toBuilder();
        addition.getMessageTypeBuilder(0).setName("FileDescriptorProto");

        var failure = assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.registerSchema(bundle(addition.build())));
        assertTrue(failure.getMessage().contains("google.protobuf.FileDescriptorProto"), failure::getMessage);
        assertTrue(failure.getMessage().contains(generated.getName()), failure::getMessage);
        assertTrue(failure.getMessage().contains(addition.getName()), failure::getMessage);

        addition.getMessageTypeBuilder(0).setName("OpenZLSchemaRegistrationExample");
        OpenZLProtobuf.registerSchema(bundle(addition.build()));
        OpenZLProtobuf.registerSchema(generated);
    }

    @Test
    void acceptsReorderedDependenciesAndChecksTheirDefinitions() {
        var first = eventFile("registration_first.proto", "registration_first", Type.TYPE_INT32);
        var second = eventFile("registration_second.proto", "registration_second", Type.TYPE_INT32);
        var parent = eventFile("registration_parent.proto", "registration_parent", Type.TYPE_INT32).toBuilder()
                .addDependency(first.getName()).addDependency(second.getName()).addPublicDependency(0).build();
        OpenZLProtobuf.registerSchema(bundle(parent, first, second));
        var reorderedParent = parent.toBuilder().setDependency(0, second.getName()).setDependency(1, first.getName())
                .setPublicDependency(0, 1).build();
        OpenZLProtobuf.registerSchema(bundle(second, reorderedParent, first));

        var conflictingDependency = eventFile(first.getName(), first.getPackage(), Type.TYPE_STRING);
        assertConflict(() -> OpenZLProtobuf.registerSchema(bundle(parent, conflictingDependency)), first.getName());
    }

    @Test
    void aFailedBundleDoesNotRegisterAnyFiles() {
        var first = eventFile("registration_pending.proto", "registration_pending", Type.TYPE_INT32);
        var broken = eventFile("registration_invalid.proto", "registration_invalid", Type.TYPE_INT32).toBuilder()
                .addDependency("registration_missing.proto").build();
        assertThrows(IllegalStateException.class, () -> OpenZLProtobuf.registerSchema(bundle(first, broken)));

        var different = eventFile(first.getName(), first.getPackage(), Type.TYPE_STRING);
        OpenZLProtobuf.registerSchema(bundle(different));
        assertConflict(() -> OpenZLProtobuf.registerSchema(bundle(first)), first.getName());
        var repaired = broken.toBuilder().clearDependency().build();
        assertDoesNotThrow(() -> OpenZLProtobuf.registerSchema(bundle(repaired)));
    }

    @Test
    void concurrentIncompatibleRegistrationsChooseOneDefinition() throws Exception {
        String name = "registration_concurrent.proto";
        var first = eventFile(name, "registration_concurrent", Type.TYPE_INT32);
        var second = eventFile(name, "registration_concurrent", Type.TYPE_STRING);
        var start = new CountDownLatch(1);
        var callers = Executors.newFixedThreadPool(2);
        try {
            var firstResult = callers.submit(() -> tryRegistration(start, first));
            var secondResult = callers.submit(() -> tryRegistration(start, second));
            start.countDown();
            boolean firstRegistered = firstResult.get(5, TimeUnit.SECONDS);
            assertTrue(firstRegistered != secondResult.get(5, TimeUnit.SECONDS));
            OpenZLProtobuf.registerSchema(bundle(firstRegistered ? first : second));
            assertConflict(() -> OpenZLProtobuf.registerSchema(bundle(firstRegistered ? second : first)), name);
        } finally {
            callers.shutdownNow();
        }
    }

    private static boolean tryRegistration(CountDownLatch start, FileDescriptorProto file) throws InterruptedException {
        assertTrue(start.await(5, TimeUnit.SECONDS));
        try {
            OpenZLProtobuf.registerSchema(bundle(file));
            return true;
        } catch (IllegalArgumentException ex) {
            assertTrue(ex.getMessage().contains(file.getName()), ex::getMessage);
            return false;
        }
    }

    private static Descriptors.Descriptor descriptor(FileDescriptorProto file) throws Exception {
        var descriptor = Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[0])
                .findMessageTypeByName("Event");
        assertNotNull(descriptor);
        return descriptor;
    }

    private static FileDescriptorProto eventFile(String name, String namespace, Type type) {
        return FileDescriptorProto.newBuilder().setName(name).setPackage(namespace).setSyntax("proto3")
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Event")
                        .addField(DescriptorProtos.FieldDescriptorProto.newBuilder()
                                .setName("event_id").setNumber(1).setType(type)))
                .build();
    }

    private static byte[] bundle(FileDescriptorProto... files) {
        return DescriptorProtos.FileDescriptorSet.newBuilder().addAllFile(List.of(files)).build().toByteArray();
    }

    private static void assertConflict(org.junit.jupiter.api.function.Executable action, String name) {
        var error = assertThrows(IllegalArgumentException.class, action);
        assertTrue(error.getMessage().contains(name), error::getMessage);
    }
}

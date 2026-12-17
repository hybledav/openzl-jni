package io.github.hybledav;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import javax.tools.ToolProvider;
import java.io.StringWriter;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;
import java.util.stream.Collectors;

import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assertions.fail;

public class TestNativeSymbolParity {

    @Test
    public void checkedHeadersMatchEveryJavaNativeDeclaration(@TempDir Path temp) throws Exception {
        Path freshHeaders = Files.createDirectory(temp.resolve("headers"));
        Path classes = Files.createDirectory(temp.resolve("classes"));
        Path checkedHeaders = Path.of("..", "generated");
        List<Path> sources;
        try (var files = Files.walk(Path.of("src", "main", "java"))) {
            sources = files.filter(path -> path.toString().endsWith(".java"))
                    .sorted().collect(Collectors.toList());
        }

        var compiler = ToolProvider.getSystemJavaCompiler();
        assertNotNull(compiler, "JNI declaration verification requires a JDK");
        var diagnostics = new StringWriter();
        var options = List.of("--release", "11", "-proc:none",
                "-classpath", System.getProperty("surefire.test.class.path", System.getProperty("java.class.path")),
                "-d", classes.toString(), "-h", freshHeaders.toString());
        try (var fileManager = compiler.getStandardFileManager(null, null, StandardCharsets.UTF_8)) {
            boolean compiled = compiler.getTask(diagnostics, fileManager, null, options, null,
                    fileManager.getJavaFileObjectsFromPaths(sources)).call();
            assertTrue(compiled, diagnostics::toString);
        }

        Set<String> expected = headerNames(freshHeaders);
        assertTrue(!expected.isEmpty(), "javac did not generate any JNI headers");
        assertEquals(expected, headerNames(checkedHeaders), "JNI header files differ from javac -h output");
        for (String filename : expected) {
            assertEquals(readHeader(freshHeaders.resolve(filename)), readHeader(checkedHeaders.resolve(filename)),
                    "JNI declarations differ in " + filename + ". Regenerate the headers with javac -h.");
        }
    }

    private static Set<String> headerNames(Path directory) throws Exception {
        try (var files = Files.list(directory)) {
            return files.map(path -> path.getFileName().toString()).filter(name -> name.endsWith(".h"))
                    .collect(Collectors.toCollection(TreeSet::new));
        }
    }

    private static String readHeader(Path path) throws Exception {
        return Files.readString(path).replace("\r\n", "\n");
    }

    @Test
    public void trainNativeSymbolIsCallable() throws Exception {
        OpenZLNative.load();

        Method trainNative = OpenZLCompressor.class.getDeclaredMethod(
                "trainNative",
                String.class,
                byte[][].class,
                int.class,
                int.class,
                int.class,
                boolean.class);
        trainNative.setAccessible(true);

        byte[][] inputs = new byte[][] {
                "a".getBytes(),
                "b".getBytes(),
                "c".getBytes()
        };

        Object result;
        try {
            result = trainNative.invoke(null, "serial", inputs, 1, 1, 0, false);
        } catch (InvocationTargetException ex) {
            Throwable cause = ex.getCause();
            if (cause instanceof UnsatisfiedLinkError) {
                fail("trainNative symbol is missing or not linked: " + cause.getMessage());
            }
            throw ex;
        }

        assertNotNull(result);
        assertTrue(((byte[][]) result).length >= 1);
    }

    @Test
    public void destroyCompressorHandleNativeSymbolIsCallable() throws Exception {
        OpenZLNative.load();

        Method destroyByHandle = OpenZLCompressor.class
                .getDeclaredMethod("destroyCompressorHandleNative", long.class);
        destroyByHandle.setAccessible(true);

        assertDoesNotThrow(() -> {
            try {
                destroyByHandle.invoke(null, 0L);
            } catch (InvocationTargetException ex) {
                Throwable cause = ex.getCause();
                if (cause instanceof UnsatisfiedLinkError) {
                    fail("destroyCompressorHandleNative symbol is missing: " + cause.getMessage());
                }
                if (cause instanceof RuntimeException) {
                    throw (RuntimeException) cause;
                }
                if (cause instanceof Error) {
                    throw (Error) cause;
                }
                throw new RuntimeException(cause);
            }
        });
    }
}

// SPDX-License-Identifier: AGPL-3.0-only
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import org.luaj.vm2.Globals;
import org.luaj.vm2.LuaValue;
import org.luaj.vm2.lib.jse.JsePlatform;

// Generic offline LuaJ runner for numeric/codegen semantic tests.
// Usage: java -cp <runner-classes;luaj-jars> LuaSemRunner <script.lua>
// Prints the script's returned string to stdout; Lua runtime/assertion errors fail with non-zero exit.
public class LuaSemRunner {
    public static void main(String[] args) throws Exception {
        Globals g = JsePlatform.standardGlobals();
        String code = Files.readString(Path.of(args[0]), StandardCharsets.UTF_8);
        LuaValue res = g.load(code, "avatarc_sem_test").call();
        System.out.println(res.tojstring());
    }
}

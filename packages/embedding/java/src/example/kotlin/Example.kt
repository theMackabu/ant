import dev.ant.embed.Isolate
import dev.ant.embed.JsException
import dev.ant.embed.ModuleLoader
import dev.ant.embed.Value
import java.time.Duration
import kotlin.system.exitProcess

fun expect(condition: Boolean, what: String) {
    if (!condition) throw IllegalStateException("unexpected result: $what")
}

fun header(number: Int, title: String) {
    println()
    println("  Example $number: $title")
    println("  " + "─".repeat(56))
}

fun hostFunctions() {
    header(1, "Kotlin Functions")
    Isolate.create().use { js ->
        val global = js.global()

        global["add"] = js.function("add", 2) { call ->
            val a = call.arg(0).asNumber() ?: throw JsException.typeError("add() expects two numbers")
            val b = call.arg(1).asNumber() ?: throw JsException.typeError("add() expects two numbers")
            call.isolate().number(a + b)
        }

        global["describe"] = js.function("describe", 1) { call ->
            val point = call.arg(0)
            call.isolate().string("(${point["x"]}, ${point["y"]})")
        }

        val sum = js.eval("add(10, 32)")
        val described = js.eval("describe({ x: 3, y: 4 })")
        val rejected = js.eval("try { add('one', 2) } catch (e) { e.constructor.name + ': ' + e.message }")

        println("  add(10, 32) = $sum")
        println("  describe({ x: 3, y: 4 }) = $described")
        println("  add('one', 2) -> $rejected")

        expect(sum.asNumber() == 42.0, "add")
        expect(described.asString() == "(3, 4)", "describe")
        expect(rejected.asString() == "TypeError: add() expects two numbers", "error mapping")
    }
}

fun valuesAndErrors() {
    header(2, "Values, Errors and Collections")
    Isolate.create().use { js ->
        val config = js.`object`()
        config["name"] = "MyApp"
        config["retries"] = 3
        config["debug"] = true
        js.global()["config"] = config

        val kept: List<Value> = (0 until 500).map { js.eval("({ index: $it, label: 'item-' + $it })") }
        js.eval("for (let i = 0; i < 100000; i++) ({ junk: [i, 'x' + i] })")
        js.collectGarbage()

        println("  keys: ${config.keys()}")
        println("  inspect: ${config.inspect()}")
        println("  kept ${kept.size} objects, last label: ${kept.last()["label"]}")

        expect(config.keys() == listOf("name", "retries", "debug"), "keys")
        expect(kept.last()["label"].asString() == "item-499", "rooted values")

        try {
            js.eval("throw new RangeError('too far')")
            throw IllegalStateException("unexpected success")
        } catch (error: JsException) {
            println("  caught: ${error.message} (name: ${error.value()["name"]})")
            expect(error.value()["name"].asString() == "RangeError", "thrown value")
        }
    }
}

fun asyncWork() {
    header(3, "Promises and the Event Loop")
    Isolate.create().use { js ->
        val module = js.evalModule(
            "embed/async.mjs",
            """
            export const later = ms => new Promise(resolve => setTimeout(() => resolve('after ' + ms + 'ms'), ms));
            export class Counter { count = 0; increment() { return ++this.count } }
            """.trimIndent(),
        )

        val awaited = js.await(module.callMethod("later", 5))
        println("  await(): $awaited")
        expect(awaited.asString() == "after 5ms", "await")

        val counter = module["Counter"].construct()
        repeat(3) { counter.callMethod("increment") }
        println("  counter.count = ${counter["count"]}")
        expect(counter["count"].asNumber() == 3.0, "counter")

        val promise = js.promise()
        js.global()["hostPromise"] = promise
        js.eval("hostPromise.then(v => { globalThis.delivered = v })")
        promise.resolve("a value from Kotlin")
        js.runMicrotasks()
        println("  host promise resolved with ${js.eval("delivered")}")
        expect(js.eval("delivered").asString() == "a value from Kotlin", "host promise")
    }
}

class Sandbox : ModuleLoader {
    override fun resolve(js: Isolate, specifier: String, referrer: String): Value? {
        println("  resolve: '$specifier' from $referrer")
        return when (specifier) {
            "./math" -> js.string("app:math")
            "host:config" -> js.string("app:config")
            else -> null
        }
    }

    override fun load(js: Isolate, key: String): Value = when (key) {
        "app:math" -> js.string("export const square = x => x * x;")
        "app:config" -> js.`object`().also { it["limit"] = 3 }
        else -> throw JsException("Cannot load '$key'")
    }
}

fun sandboxedModules() {
    header(4, "Sandboxed Modules")
    Isolate.bare().use { js ->
        try {
            js.evalModule("sandbox/untrusted.mjs", "import fs from 'node:fs';")
            throw IllegalStateException("a bare isolate imported node:fs")
        } catch (denied: JsException) {
            println("  No loader: ${denied.message}")
        }

        js.setModuleLoader(Sandbox())
        val module = js.evalModule(
            "sandbox/main.mjs",
            "import { square } from './math'; import config from 'host:config'; export const area = square(config.limit);",
        )

        println("  area: ${module["area"]}")
        expect(module["area"].asNumber() == 9.0, "area")
    }
}

fun stoppingAScript() {
    header(5, "Stopping a Script")
    Isolate.create(Isolate.Options().interruptible()).use { js ->
        try {
            js.eval("for (;;) {}", Duration.ofMillis(50))
            throw IllegalStateException("the loop returned")
        } catch (error: JsException) {
            println("  timed out: ${error.message} (interrupt: ${error.isInterrupt})")
            expect(error.isInterrupt, "timeout is an interrupt")
        }

        println("  afterwards: ${js.eval("20 + 22")}")
        expect(js.eval("20 + 22").asNumber() == 42.0, "usable after an interrupt")
    }
}

fun main() {
    try {
        println("  Engine: ${Isolate.version()}")
        hostFunctions()
        valuesAndErrors()
        asyncWork()
        sandboxedModules()
        stoppingAScript()
    } catch (error: Throwable) {
        error.printStackTrace()
        exitProcess(1)
    }
}

"""IBus engine for confirmed device text. Physical keyboard keys pass through."""
import sys
from concurrent.futures import Future
from threading import Event, Thread

NAME = "org.freedesktop.IBus.FlickKana"
ENGINE = "flick-kana"


def run():
    import gi
    gi.require_version("IBus","1.0")
    from gi.repository import IBus, GLib
    from flick_link import Link
    IBus.init()
    bus = IBus.Bus()
    if not bus.is_connected():
        sys.exit("Start IBus first")
    state = {"engine":None, "generation":0}

    class Engine(IBus.Engine):
        __gtype_name__ = "FlickKanaInputEngine"
        purpose = IBus.InputPurpose.FREE_FORM

        def do_focus_in(self):
            state["generation"] += 1
            state["engine"] = self

        def do_focus_out(self):
            if state["engine"] is self:
                state["engine"] = None

        def do_focus_in_id(self, path, client):
            self.do_focus_in()

        def do_focus_out_id(self, path):
            self.do_focus_out()

        def do_disable(self):
            self.do_focus_out()

        def do_set_content_type(self, purpose, hints):
            if self.purpose != purpose:
                self.purpose = purpose
                state["generation"] += 1

        def do_process_key_event(self, keyval, keycode, modifiers):
            return False

    def field():
        engine = state["engine"]
        if engine and engine.purpose not in (IBus.InputPurpose.PASSWORD, IBus.InputPurpose.PIN):
            return state["generation"]
        return None

    def insert(token, word):
        if field() != token:
            return False
        state["engine"].commit_text(IBus.Text.new_from_string(word))
        return True

    factory = IBus.Factory.new(bus.get_connection())
    factory.add_engine(ENGINE, Engine.__gtype__)
    component = IBus.Component.new(NAME, "Flick Kana receiver", "1.0", "", "Flick", "", "", "")
    desc = IBus.EngineDesc.new(ENGINE, "Flick Kana", "ESP32 confirmed text", "ja", "", "Flick", "", "default")
    component.add_engine(desc)
    if not bus.register_component(component):
        sys.exit("IBus registration failed")
    link, loop = Link(), GLib.MainLoop()
    stopped = Event()

    def on_ui(fn, *args):
        result = Future()
        def invoke():
            if not result.set_running_or_notify_cancel():
                return False
            try:
                result.set_result(fn(*args))
            except Exception as exc:
                result.set_exception(exc)
            return False
        GLib.idle_add(invoke)
        try:
            return result.result(timeout=2)
        except TimeoutError:
            result.cancel()
            raise

    def receive():
        # A long BLE transfer must not delay IBus focus-out or content-type events.
        while not stopped.wait(.045):
            try:
                link.step(lambda: on_ui(field), lambda token, word: on_ui(insert, token, word))
            except TimeoutError:
                continue

    bus.connect("disconnected", lambda *_: loop.quit())
    Thread(target=receive, daemon=True).start()
    print("Flick Kana ready. Select it with: ibus engine flick-kana", flush=True)
    try:
        loop.run()
    finally:
        stopped.set()


if __name__ == "__main__":
    run()

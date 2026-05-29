#include "panic.hpp"
#include "serial.hpp"

#include <boost/sml.hpp>

namespace {
namespace sml = boost::sml;

struct Idle {};
struct SeenSyn {};
struct Established {};

struct Syn {};
struct Ack {};
struct Reset {};

struct TcpHandshake {
    auto operator()() const {
        using namespace sml;

        return make_transition_table(
            *state<Idle> + event<Syn> = state<SeenSyn>,
             state<SeenSyn> + event<Ack> = state<Established>,
             state<SeenSyn> + event<Reset> = state<Idle>,
             state<Established> + event<Reset> = state<Idle>
        );
    }
};

void expect(bool condition) {
    if (!condition) {
        panic("sml smoke test failed");
    }
}
}

extern "C" void moonshot_sml_smoke_test() {
    sml::sm<TcpHandshake> machine{};

    expect(machine.is(sml::state<Idle>));
    machine.process_event(Syn{});
    expect(machine.is(sml::state<SeenSyn>));
    machine.process_event(Ack{});
    expect(machine.is(sml::state<Established>));
    machine.process_event(Reset{});
    expect(machine.is(sml::state<Idle>));

    serial::write("sml smoke test passed\n");
}

#include "player_navigation.hpp"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    dormhub::PlayerNavigation navigation{};
    bool controls[12]{};
    // A single-click cycle must reach every music action and the overview exit.
    for (unsigned i = 0; i < 12; ++i) {
        controls[navigation.control] = true;
        navigation.move(true, 0, 12);
    }
    for (bool reachable : controls) assert(reachable);
    assert(navigation.control == 0);
    navigation.move(false, 0, 12);
    assert(navigation.control == 11);

    // Opening a full library at the current track and wrapping must reach all
    // tracks as well as refresh and return, without skipping the last page.
    navigation.open_library(500, 497);
    assert(navigation.cursor == 497 && navigation.top(500) == 496);
    for (bool forward : {true, false}) {
        bool choices[502]{};
        for (unsigned i = 0; i < 502; ++i) {
            assert(navigation.cursor <= 501);
            choices[navigation.cursor] = true;
            const auto top = navigation.top(500);
            if (navigation.cursor < 500) {
                assert(navigation.cursor >= top && navigation.cursor < top + 4U);
            } else {
                assert(top == 496); // Refresh and return retain the final page.
            }
            navigation.move(forward, 500, 12);
        }
        for (bool reachable : choices) assert(reachable);
        assert(navigation.cursor == 497);
    }
    navigation.open_library(500, 499);
    assert(navigation.cursor == 499 && navigation.top(500) == 496);
    navigation.move(true, 500, 12);
    assert(navigation.cursor == 500); // Refresh.
    navigation.reconcile(500);
    navigation.move(true, 500, 12);
    assert(navigation.cursor == 501); // Return after a full refresh.
    navigation.move(true, 500, 12);
    assert(navigation.cursor == 0);

    // A scan shrinking the list at the refresh choice still leaves return
    // reachable; expanding back to 500 then opens the current last track.
    navigation.cursor = 500;
    navigation.reconcile(3);
    assert(navigation.cursor == 4 && navigation.top(3) == 0);
    navigation.open_library(500, 499);
    navigation.move(true, 500, 12);
    navigation.move(true, 500, 12);

    // Removing the SD card or rescanning a smaller directory keeps a safe exit.
    navigation.reconcile(0);
    assert(navigation.cursor == 1);
    navigation.move(true, 0, 12);
    assert(navigation.cursor == 0); // Refresh, despite an empty library.
    navigation.move(true, 0, 12);
    assert(navigation.cursor == 1); // Return.
    navigation.move(false, 0, 12);
    assert(navigation.cursor == 0 && navigation.top(0) == 0);
    navigation.open_library(3, 65535);
    assert(navigation.cursor == 0 && navigation.top(3) == 0);
    navigation.move(false, 3, 12);
    assert(navigation.cursor == 4); // Return in a three-track library.
    std::puts("Player single-button reachability and 500-track library navigation tests passed");
}

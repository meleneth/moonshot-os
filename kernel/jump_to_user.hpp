#pragma once

extern "C" void jump_to_user(
    void (*entry)(void*),
    void* start,
    void* stack_top
);

extern "C" void local_probe(void*);

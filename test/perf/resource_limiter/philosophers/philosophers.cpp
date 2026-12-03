/*
    Copyright (c) 2026 UXL Foundation Contributors

    Licensed under the Apache License, Version 2.0 (the "License");
    you may not use this file except in compliance with the License.
    You may obtain a copy of the License at

        http://www.apache.org/licenses/LICENSE-2.0

    Unless required by applicable law or agreed to in writing, software
    distributed under the License is distributed on an "AS IS" BASIS,
    WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    See the License for the specific language governing permissions and
    limitations under the License.
*/

#define TBB_PREVIEW_FLOW_GRAPH_FEATURES 1
#include <tbb/flow_graph.h>
#include <tbb/tick_count.h>
#include "resource_common.h"
#include <atomic>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#ifndef USE_TRACE
#define USE_TRACE 1
#endif

#if USE_TRACE > 0
#include "trace_collector.h"
#else
class TraceCollector; // only ever passed around as a null pointer
#endif

int g_num_meals = 100;
double g_eat_time_us = 10000;
double g_think_time_us = 0;

// hardcoded to five philosophers
constexpr int num_philosophers = 5;
const char* const names[num_philosophers] = { "Archimedes", "Bakunin", "Confucius", "Democritus", "Euclid" };

class philosopher_base {
public:
    philosopher_base(const philosopher_base&) = delete;
    philosopher_base& operator=(const philosopher_base&) = delete;

    const char* name() const { return names[my_id]; }
    int meals_eaten() const { return my_meals_eaten.load(); }

    // The plates delivered but not yet eaten, including one being eaten. Called only from
    // the thread that delivers the plates.
    int active_plates() const { return my_plates_delivered - my_meals_eaten.load(); }

    // Called only from the thread that delivers the plates.
    void deliver_plate(int plate) {
        ++my_plates_delivered;
        my_input_port->try_put(plate);
    }

protected:
    philosopher_base(tbb::flow::graph& g, int id, TraceCollector* tcp = nullptr) : my_id(id), my_tcp(tcp) {
#if USE_TRACE > 0
        my_eating_name = std::string(names[id]) + "_is_eating";
        my_thinking_name = std::string(names[id]) + "_is_thinking";
#endif
        if (g_think_time_us > 0) {
            my_think_node = std::make_unique<think_node_type>(g, 1, [this](int plate) {
#if USE_TRACE > 0
                ScopedTraceEvent ev(*my_tcp, my_thinking_name, num_philosophers + my_id + 1);
#endif
                busy_wait_us(g_think_time_us);
                return plate;
            });
        }
    }

    void set_eat_input(tbb::flow::receiver<int>& eat_input) {
        if (my_think_node) {
            tbb::flow::make_edge(*my_think_node, eat_input);
            my_input_port = my_think_node.get();
        } else {
            my_input_port = &eat_input;
        }
    }

    template <typename OutputPort>
    void eat(int plate, counting_resource* left, counting_resource* right, OutputPort& out) {
#if USE_TRACE > 0
        ScopedTraceEvent ev(*my_tcp, my_eating_name, my_id + 1);
#endif
        left->use();
        right->use();
        busy_wait_us(g_eat_time_us);
        out.try_put(plate); // the output is not connected to anything
        ++my_meals_eaten;
    }

private:
    using think_node_type = tbb::flow::function_node<int, int>;

    int my_id;
    TraceCollector* my_tcp = nullptr;
#if USE_TRACE > 0
    std::string my_eating_name;
    std::string my_thinking_name;
#endif
    int my_plates_delivered = 0;
    std::atomic<int> my_meals_eaten{0};
    std::unique_ptr<think_node_type> my_think_node;
    tbb::flow::receiver<int>* my_input_port = nullptr;
};

// Join-based: each chopstick is a pointer in a buffer_node, and the eat node is a
// resource_composite_node.
class join_philosopher : public philosopher_base {
    using eat_tuple = std::tuple<int, counting_resource*, counting_resource*>;
    using eat_node_type = resource_composite_node<eat_tuple>;

public:
    using chopstick_buffer = tbb::flow::buffer_node<counting_resource*>;

    join_philosopher(tbb::flow::graph& g, int id, chopstick_buffer& left_chopstick,
                     chopstick_buffer& right_chopstick, TraceCollector* tcp)
        : philosopher_base(g, id, tcp),
          my_eat_node(g, 1, [this](const eat_tuple& in, eat_node_type::body_ports_type& ports) {
              counting_resource* left = std::get<1>(in);
              counting_resource* right = std::get<2>(in);
              eat(std::get<0>(in), left, right, std::get<0>(ports));
              std::get<1>(ports).try_put(left); // put the chopsticks back
              std::get<2>(ports).try_put(right);
          })
    {
        tbb::flow::make_edge(left_chopstick, tbb::flow::input_port<1>(my_eat_node));
        tbb::flow::make_edge(right_chopstick, tbb::flow::input_port<2>(my_eat_node));
        tbb::flow::make_edge(tbb::flow::output_port<1>(my_eat_node), left_chopstick);
        tbb::flow::make_edge(tbb::flow::output_port<2>(my_eat_node), right_chopstick);
        set_eat_input(tbb::flow::input_port<0>(my_eat_node));
    }

private:
    eat_node_type my_eat_node;
};

// resource_limiter: each chopstick is a pointer held by its own resource_limiter, and the eat
// node is a resource_limited_node.
class limiter_philosopher : public philosopher_base {
    using eat_node_type = tbb::flow::resource_limited_node<int, std::tuple<int>>;

public:
    using chopstick_limiter = tbb::flow::resource_limiter<counting_resource*>;

    limiter_philosopher(tbb::flow::graph& g, int id, chopstick_limiter& left_chopstick,
                        chopstick_limiter& right_chopstick, TraceCollector* tcp)
        : philosopher_base(g, id, tcp),
          my_eat_node(g, 1, std::tie(left_chopstick, right_chopstick),
              [this](const int& plate, eat_node_type::output_ports_type& ports,
                     counting_resource*& left, counting_resource*& right) {
                  eat(plate, left, right, std::get<0>(ports));
              })
    {
        set_eat_input(my_eat_node);
    }

private:
    eat_node_type my_eat_node;
};

#if USE_TRACE > 0
// One track for each philosopher's eating and, with a think time, one for their thinking.
// A philosopher's eat node and think node are both serial, so slices on a track never overlap.
void add_track_names(TraceCollector& tc) {
    for (int i = 0; i < num_philosophers; ++i) {
        tc.add_thread_name(i + 1, names[i]);
        if (g_think_time_us > 0) {
            tc.add_thread_name(num_philosophers + i + 1, std::string(names[i]) + " thinking");
        }
    }
}
#endif

// The round number, the total of active plates, and then the active plates of each philosopher.
// The total is the sum of the other columns.
template <typename Philosopher>
void write_csv_line(std::ostream& csv_file, int round,
                    const std::vector<std::unique_ptr<Philosopher>>& philosophers) {
    int active[num_philosophers];
    int total = 0;
    for (int i = 0; i < num_philosophers; ++i) {
        active[i] = philosophers[i]->active_plates();
        total += active[i];
    }
    csv_file << round << ", " << total;
    for (int count : active) {
        csv_file << ", " << count;
    }
    csv_file << std::endl;
}

// The part of a run that is the same for both implementations: deliver the plates, wait until
// every one has been eaten, and report how long that took.
template <typename Philosopher>
void serve_meals(tbb::flow::graph& g, const std::vector<std::unique_ptr<Philosopher>>& philosophers,
                 std::ostream* csv_file, const char* csv_label) {
    if (csv_file) {
        *csv_file << csv_label << " iteration, active messages";
        for (const char* philosopher_name : names) {
            *csv_file << ", " << philosopher_name;
        }
        *csv_file << std::endl;
    }

    tbb::tick_count start_time = tbb::tick_count::now();
    for (int i = 0; i < g_num_meals; ++i) {
        if (i > 1) {
            busy_wait_us(2.5 * g_eat_time_us);
        }
        if (csv_file) {
            write_csv_line(*csv_file, i, philosophers);
        }
        for (const auto& philosopher : philosophers) {
            philosopher->deliver_plate(i);
        }
    }
    g.wait_for_all();
    tbb::tick_count end_time = tbb::tick_count::now();

    if (csv_file) {
        *csv_file << "total time (us), " << (end_time - start_time).seconds() * 1e6 << std::endl;
    } else {
        std::cout << "Elapsed time: " << (end_time - start_time).seconds() << " seconds" << std::endl;
    }
}

// Every plate was eaten once, and each chopstick was used for every meal of the two
// philosophers who share it.
template <typename Philosopher>
bool check_meals(const char* variant, const std::vector<std::unique_ptr<Philosopher>>& philosophers,
                 const counting_resource (&chopsticks)[num_philosophers]) {
    bool ok = true;
    for (const auto& philosopher : philosophers) {
        if (philosopher->meals_eaten() != g_num_meals) {
            std::cerr << "Error: " << variant << ": " << philosopher->name() << " ate "
                      << philosopher->meals_eaten() << " meals instead of " << g_num_meals << std::endl;
            ok = false;
        }
    }
    const std::size_t expected_uses = 2 * static_cast<std::size_t>(g_num_meals);
    for (int i = 0; i < num_philosophers; ++i) {
        const std::size_t uses = chopsticks[i].counter.load();
        if (uses != expected_uses) {
            std::cerr << "Error: " << variant << ": chopstick " << i << " was used " << uses
                      << " times instead of " << expected_uses << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool run_philosophers_using_joins() {
#if USE_TRACE > 0
    TraceCollector tc("philosophers_joins.json", /*pid=*/200, /*category=*/"philosophers");
    add_track_names(tc);
    std::ofstream csv_file("philosophers_joins.csv");
    TraceCollector* tcp = &tc;
    std::ostream* csvp = &csv_file;
#else
    TraceCollector* tcp = nullptr;
    std::ostream* csvp = nullptr;
#endif

    // Five chopsticks, one between each pair of neighbours
    counting_resource chopsticks[num_philosophers];

    tbb::flow::graph g;

    // Each chopstick is a pointer in its own buffer_node
    std::vector<std::unique_ptr<join_philosopher::chopstick_buffer>> chopstick_buffers;
    for (int i = 0; i < num_philosophers; ++i) {
        chopstick_buffers.push_back(std::make_unique<join_philosopher::chopstick_buffer>(g));
        chopstick_buffers.back()->try_put(&chopsticks[i]);
    }

    std::vector<std::unique_ptr<join_philosopher>> philosophers;
    for (int i = 0; i < num_philosophers; ++i) {
        philosophers.push_back(std::make_unique<join_philosopher>(
            g, i, *chopstick_buffers[i], *chopstick_buffers[(i + 1) % num_philosophers], tcp));
    }

    serve_meals(g, philosophers, csvp, "join");
    return check_meals("philosophers_joins", philosophers, chopsticks);
}

bool run_philosophers_using_limiters() {
#if USE_TRACE > 0
    TraceCollector tc("philosophers_limited.json", /*pid=*/100, /*category=*/"philosophers");
    add_track_names(tc);
    std::ofstream csv_file("philosophers_limited.csv");
    TraceCollector* tcp = &tc;
    std::ostream* csvp = &csv_file;
#else
    TraceCollector* tcp = nullptr;
    std::ostream* csvp = nullptr;
#endif

    // Five chopsticks, one between each pair of neighbours
    counting_resource chopsticks[num_philosophers];

    tbb::flow::graph g;

    // Each limiter holds one handle -- a pointer to its chopstick, as in the join version --
    // so a counting_resource is never copied.
    using chopstick_limiter = limiter_philosopher::chopstick_limiter;
    std::vector<std::unique_ptr<chopstick_limiter>> chopstick_limiters;
    for (int i = 0; i < num_philosophers; ++i) {
        chopstick_limiters.push_back(std::unique_ptr<chopstick_limiter>(new chopstick_limiter{&chopsticks[i]}));
    }

    std::vector<std::unique_ptr<limiter_philosopher>> philosophers;
    for (int i = 0; i < num_philosophers; ++i) {
        philosophers.push_back(std::make_unique<limiter_philosopher>(
            g, i, *chopstick_limiters[i], *chopstick_limiters[(i + 1) % num_philosophers], tcp));
    }

    serve_meals(g, philosophers, csvp, "limited");
    return check_meals("philosophers_limited", philosophers, chopsticks);
}

int main() {
    bool joins_ok = run_philosophers_using_joins();
    bool limiters_ok = run_philosophers_using_limiters();
    return joins_ok && limiters_ok ? 0 : 1;
}

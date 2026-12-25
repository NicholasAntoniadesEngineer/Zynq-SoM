#include "route_run_prep_internal.hpp"

namespace schgen::route {
namespace run_detail {
namespace {

Exit exit_along(const Board& board, std::size_t id, Point centre, Nm wide, Nm tall, const NetClass& entry,
                bool along_x, Nm sign) {
    const Nm length = along_x ? wide : tall;
    const Nm reach = length / 2 + board.rules.vias[entry.via].pad + entry.clearance;
    const Point end = along_x ? Point{centre.x + sign * reach, centre.y} : Point{centre.x, centre.y + sign * reach};
    return Exit{id, centre, end, along_x, sign, std::min(wide, tall), length, 0, false};
}

void collect_part_exits(const World& world, const std::vector<std::size_t>& ids, const std::vector<std::size_t>& all,
                        bool turn, std::vector<Exit>& exits) {
    const Board& board = world.board();
    double middle_x = 0.0;
    double middle_y = 0.0;
    for (const std::size_t id : all) {
        middle_x += static_cast<double>(centre_of(board.fixed[id]).x);
        middle_y += static_cast<double>(centre_of(board.fixed[id]).y);
    }
    middle_x /= static_cast<double>(all.size());
    middle_y /= static_cast<double>(all.size());
    for (const std::size_t id : ids) {
        const Item& pad = board.fixed[id];
        if (pad.net == no_net) continue;
        const Box bound = pad.shape.bound();
        const Nm wide = bound.x1 - bound.x0;
        const Nm tall = bound.y1 - bound.y0;
        if (wide == tall) continue;
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
        bool crowded = false;
        for (const std::size_t other : ids)
            if (other != id && !apart(pad.shape, board.fixed[other].shape, entry.track + 2 * entry.clearance)) crowded = true;
        if (!crowded) continue;
        const Point centre = centre_of(pad);
        const bool long_x = wide > tall;
        const auto outward = [&](bool along_x) {
            return (along_x ? static_cast<double>(centre.x) >= middle_x : static_cast<double>(centre.y) >= middle_y) ? Nm{1} : Nm{-1};
        };
        const std::array tried{
            exit_along(board, id, centre, wide, tall, entry, long_x, outward(long_x)),
            exit_along(board, id, centre, wide, tall, entry, !long_x, outward(!long_x)),
            exit_along(board, id, centre, wide, tall, entry, !long_x, -outward(!long_x)),
            exit_along(board, id, centre, wide, tall, entry, long_x, -outward(long_x))};
        const auto open = std::find_if(tried.begin(), tried.end(), [&](const Exit& exit) { return !shut_by(world, exit); });
        exits.push_back(!turn || open == tried.end() ? tried.front() : *open);
    }
}

void align_same_net_run(const World& world, const std::vector<std::size_t>& members, std::size_t start,
                        std::size_t stop, std::vector<Exit>& exits) {
    for (std::size_t k = start; k < stop; ++k) exits[members[k]].same_net_run = true;
    const bool ax = exits[members[start]].along_x;
    const Nm sgn = exits[members[start]].sign;
    Nm outer_coord = ax ? exits[members[start]].end.x : exits[members[start]].end.y;
    Nm inner_coord = outer_coord;
    for (std::size_t k = start + 1; k < stop; ++k) {
        const Nm c = ax ? exits[members[k]].end.x : exits[members[k]].end.y;
        if (sgn > 0) {
            outer_coord = std::max(outer_coord, c);
            inner_coord = std::min(inner_coord, c);
        } else {
            outer_coord = std::min(outer_coord, c);
            inner_coord = std::max(inner_coord, c);
        }
    }
    if (outer_coord == inner_coord) return;
    for (const Nm target_coord : {outer_coord, inner_coord}) {
        bool all_clear = true;
        for (std::size_t k = start; k < stop; ++k) {
            Exit cand = exits[members[k]];
            if (ax) cand.end.x = target_coord;
            else cand.end.y = target_coord;
            if (shut_by(world, cand)) {
                all_clear = false;
                break;
            }
        }
        if (!all_clear) continue;
        for (std::size_t k = start; k < stop; ++k) {
            if (ax) exits[members[k]].end.x = target_coord;
            else exits[members[k]].end.y = target_coord;
        }
        break;
    }
}

void group_and_rank_exit_rows(const World& world, std::vector<Exit>& exits) {
    const Board& board = world.board();
    std::map<std::tuple<std::string, bool, Nm, Nm>, std::vector<std::size_t>> rows;
    const Nm row_step = static_cast<Nm>(constants::stub_step.value);
    for (std::size_t index = 0; index < exits.size(); ++index) {
        const Exit& exit = exits[index];
        const std::string& owner = board.fixed[exit.pad].owner;
        const Nm raw_line = exit.along_x ? exit.centre.x : exit.centre.y;
        const Nm bucket_line = raw_line >= 0 ? (raw_line + row_step / 2) / row_step : (raw_line - row_step / 2) / row_step;
        rows[{owner.substr(0, owner.find('.')), exit.along_x, exit.sign, bucket_line}].push_back(index);
    }
    for (auto& [key, members] : rows) {
        std::sort(members.begin(), members.end(), [&](std::size_t a, std::size_t b) {
            return exits[a].along_x ? exits[a].centre.y < exits[b].centre.y : exits[a].centre.x < exits[b].centre.x;
        });
        for (std::size_t rank = 0; rank < members.size(); ++rank) exits[members[rank]].rank = rank;
        for (std::size_t start = 0; start < members.size();) {
            const int group_net = board.fixed[exits[members[start]].pad].net;
            std::size_t stop = start + 1;
            while (stop < members.size() && board.fixed[exits[members[stop]].pad].net == group_net) ++stop;
            if (stop - start >= 2) align_same_net_run(world, members, start, stop, exits);
            start = stop;
        }
    }
}

}

std::optional<Conflict> shut_by(const World& world, const Exit& exit) {
    const Item& pad = world.board().fixed[exit.pad];
    Item stub{ItemKind::track, pad.net, pad.first, pad.first,
              capsule(exit.centre, exit.end, (stub_floor_of(world.board(), pad.net) + 1) / 2), 0, {}, 0};
    if (world.item(exit.pad).sense) {
        stub.sense = true;
        stub.owner = pad.owner;
    }
    return world.conflict(stub);
}

std::vector<Exit> crowded_exits(const World& world, bool turn) {
    const Board& board = world.board();
    std::map<std::string, std::vector<std::size_t>> parts;
    std::map<std::string, std::vector<std::size_t>> every;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad) continue;
        const std::string part = item.owner.substr(0, item.owner.find('.'));
        every[part].push_back(id);
        if (item.first == item.last) parts[part].push_back(id);
    }
    std::vector<Exit> exits;
    for (const auto& [name, ids] : parts) {
        if (ids.size() < static_cast<std::size_t>(constants::dense_pins.value)) continue;
        collect_part_exits(world, ids, every.at(name), turn, exits);
    }
    group_and_rank_exit_rows(world, exits);
    return exits;
}

}

std::vector<ShutExit> shut_exits(const World& world) {
    std::vector<ShutExit> shut;
    for (const run_detail::Exit& exit : run_detail::crowded_exits(world, false)) {
        if (const auto hit = run_detail::shut_by(world, exit); hit && (hit->edge || hit->item < world.board().fixed.size())) {
            shut.push_back({world.board().fixed[exit.pad].owner,
                            hit->edge ? std::string("the board edge")
                                      : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner});
        }
    }
    return shut;
}

std::vector<PairNets> differential_pairs(const World& world) {
    const Board& board = world.board();
    std::vector<run_detail::Job> jobs = run_detail::jobs_of(world);
    std::stable_sort(jobs.begin(), jobs.end(), [&](const run_detail::Job& a, const run_detail::Job& b) {
        return run_detail::laid_before(board, a, b);
    });
    std::vector<const run_detail::Job*> listed;
    for (const run_detail::Job& job : jobs) listed.push_back(&job);
    std::vector<PairNets> pairs;
    for (const auto& [one, two] : run_detail::couples_of(board, listed)) pairs.push_back({jobs[one].net, jobs[two].net});
    return pairs;
}

std::vector<CrowdedPin> crowded_pins(const World& world) {
    std::vector<CrowdedPin> pins;
    for (const run_detail::Exit& exit : run_detail::crowded_exits(world, false)) {
        const std::string& owner = world.board().fixed[exit.pad].owner;
        pins.push_back({exit.pad, owner.substr(0, owner.find('.')), exit.along_x, exit.sign,
                        exit.along_x ? exit.centre.x : exit.centre.y, exit.rank});
    }
    return pins;
}

std::vector<JoinJob> join_jobs(const World& world) {
    std::vector<JoinJob> out;
    for (const run_detail::Job& job : run_detail::jobs_of(world)) {
        JoinJob entry{job.net, job.plane, {}, job.planted};
        for (const run_detail::Terminal& terminal : job.terminals) entry.terminals.push_back(terminal.items);
        out.push_back(std::move(entry));
    }
    return out;
}

}

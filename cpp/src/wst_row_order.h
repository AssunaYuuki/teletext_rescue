#pragma once

// WST services can transmit the body rows in either direction. Count short runs
// inside page transmissions, since a single damaged address can point anywhere.
class WstRowOrder {
    struct Run { int row = 0, direction = 0, length = 0; };
    Run runs_[8]{};
    int ascending_ = 0, descending_ = 0;

public:
    void header(int magazine, bool serial) {
        if (serial) for (auto &run : runs_) run = {};
        runs_[magazine] = {0, 0, 1};
    }

    void row(int magazine, int number) {
        auto &run = runs_[magazine];
        if (!run.length || run.row == number) return;
        const int step = number - run.row;
        const int direction = step > 0 ? 1 : -1;
        if (run.row && step >= -4 && step <= 4) {
            run.length = run.direction == direction ? run.length + 1 : 2;
            if (run.length >= 4) {
                if (ascending_ + descending_ >= 128) { ascending_ /= 2; descending_ /= 2; }
                if (direction > 0) ++ascending_;
                else ++descending_;
            }
        } else run.length = 1;
        run.row = number;
        run.direction = direction;
    }

    bool descending() const { return descending_ >= 12 && descending_ > ascending_ * 2; }
};

template<class Packets, class Decode>
bool wst_descending_rows(const Packets &packets, Decode decode) {
    WstRowOrder order;
    for (size_t i = 0; i < packets.size() && i < 16000; ++i) {
        const auto &packet = packets[i];
        const int a = decode(packet[0]), b = decode(packet[1]);
        if (a < 0 || b < 0) continue;
        const int magazine = a & 7, row = (a >> 3) | (b << 1);
        if (row == 0) {
            const int control = decode(packet[9]);
            order.header(magazine, control >= 0 && (control & 1));
        } else if (row <= 24) order.row(magazine, row);
    }
    return order.descending();
}

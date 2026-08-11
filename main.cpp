#include <cstdio>
#include <cstdint>
#include <cstring>

namespace {
constexpr int MAX_KEYS = 55;
constexpr const char *DB_NAME = "file_storage.db";

#pragma pack(push, 1)
struct Key {
    char index[65];
    uint32_t value;
    uint8_t active;
};

struct Node {
    uint32_t count;
    uint32_t leaf;
    uint32_t next;
    Key keys[MAX_KEYS];
    uint32_t child[MAX_KEYS + 1];
};

struct Header {
    char magic[8];
    uint32_t root;
    uint32_t nodes;
};
#pragma pack(pop)

struct Split {
    bool happened;
    Key separator;
    uint32_t right;
};

class Database {
    FILE *file_;
    Header header_;

    long offset(uint32_t id) const {
        return static_cast<long>(sizeof(Header)) +
               static_cast<long>(id) * static_cast<long>(sizeof(Node));
    }

    void read_node(uint32_t id, Node &node) {
        std::fseek(file_, offset(id), SEEK_SET);
        std::fread(&node, sizeof(node), 1, file_);
    }

    void write_node(uint32_t id, const Node &node) {
        std::fseek(file_, offset(id), SEEK_SET);
        std::fwrite(&node, sizeof(node), 1, file_);
    }

    void write_header() {
        std::fseek(file_, 0, SEEK_SET);
        std::fwrite(&header_, sizeof(header_), 1, file_);
    }

    uint32_t allocate(const Node &node) {
        uint32_t id = header_.nodes++;
        write_node(id, node);
        write_header();
        return id;
    }

    static int compare(const Key &a, const Key &b) {
        int c = std::strcmp(a.index, b.index);
        if (c != 0) return c;
        return (a.value > b.value) - (a.value < b.value);
    }

    static int lower_bound(const Node &node, const Key &key) {
        int lo = 0, hi = static_cast<int>(node.count);
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (compare(node.keys[mid], key) < 0) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }

    // Internal separators belong to the child on their right.
    static int child_position(const Node &node, const Key &key) {
        int lo = 0, hi = static_cast<int>(node.count);
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (compare(key, node.keys[mid]) >= 0) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }

    Split insert_at(uint32_t id, const Key &key) {
        Node node{};
        read_node(id, node);

        if (node.leaf) {
            int pos = lower_bound(node, key);
            if (pos < static_cast<int>(node.count) && compare(node.keys[pos], key) == 0) {
                if (!node.keys[pos].active) {
                    node.keys[pos].active = 1;
                    write_node(id, node);
                }
                return {false, {}, 0};
            }

            if (node.count < MAX_KEYS) {
                for (int i = static_cast<int>(node.count); i > pos; --i)
                    node.keys[i] = node.keys[i - 1];
                node.keys[pos] = key;
                ++node.count;
                write_node(id, node);
                return {false, {}, 0};
            }

            Key all[MAX_KEYS + 1];
            for (int i = 0, j = 0; i < MAX_KEYS + 1; ++i) {
                if (i == pos) all[i] = key;
                else all[i] = node.keys[j++];
            }
            const int left_count = (MAX_KEYS + 1) / 2;
            Node right{};
            right.leaf = 1;
            right.count = MAX_KEYS + 1 - left_count;
            right.next = node.next;
            node.count = left_count;
            for (int i = 0; i < left_count; ++i) node.keys[i] = all[i];
            for (uint32_t i = 0; i < right.count; ++i)
                right.keys[i] = all[left_count + static_cast<int>(i)];
            uint32_t right_id = allocate(right);
            node.next = right_id;
            write_node(id, node);
            return {true, right.keys[0], right_id};
        }

        int pos = child_position(node, key);
        Split split = insert_at(node.child[pos], key);
        if (!split.happened) return split;

        if (node.count < MAX_KEYS) {
            for (int i = static_cast<int>(node.count); i > pos; --i)
                node.keys[i] = node.keys[i - 1];
            for (int i = static_cast<int>(node.count) + 1; i > pos + 1; --i)
                node.child[i] = node.child[i - 1];
            node.keys[pos] = split.separator;
            node.child[pos + 1] = split.right;
            ++node.count;
            write_node(id, node);
            return {false, {}, 0};
        }

        Key all_keys[MAX_KEYS + 1];
        uint32_t all_child[MAX_KEYS + 2];
        for (int i = 0; i < pos; ++i) all_keys[i] = node.keys[i];
        all_keys[pos] = split.separator;
        for (int i = pos; i < MAX_KEYS; ++i) all_keys[i + 1] = node.keys[i];
        for (int i = 0; i <= pos; ++i) all_child[i] = node.child[i];
        all_child[pos + 1] = split.right;
        for (int i = pos + 1; i <= MAX_KEYS; ++i) all_child[i + 1] = node.child[i];

        const int promote = (MAX_KEYS + 1) / 2;
        Node right{};
        right.leaf = 0;
        node.count = promote;
        right.count = MAX_KEYS - promote;
        for (int i = 0; i < promote; ++i) node.keys[i] = all_keys[i];
        for (int i = 0; i <= promote; ++i) node.child[i] = all_child[i];
        for (uint32_t i = 0; i < right.count; ++i)
            right.keys[i] = all_keys[promote + 1 + static_cast<int>(i)];
        for (uint32_t i = 0; i <= right.count; ++i)
            right.child[i] = all_child[promote + 1 + static_cast<int>(i)];
        uint32_t right_id = allocate(right);
        write_node(id, node);
        return {true, all_keys[promote], right_id};
    }

    uint32_t find_leaf(const Key &key, Node &leaf) {
        uint32_t id = header_.root;
        for (;;) {
            read_node(id, leaf);
            if (leaf.leaf) return id;
            id = leaf.child[child_position(leaf, key)];
        }
    }

public:
    Database() : file_(std::fopen(DB_NAME, "r+b")) {
        if (file_ && (std::fread(&header_, sizeof(header_), 1, file_) != 1 ||
                      std::memcmp(header_.magic, "FSDBv1", 7) != 0)) {
            std::fclose(file_);
            file_ = nullptr;
        }
        if (!file_) {
            file_ = std::fopen(DB_NAME, "w+b");
            std::memset(&header_, 0, sizeof(header_));
            std::memcpy(header_.magic, "FSDBv1", 7);
            Node root{};
            root.leaf = 1;
            header_.root = 0;
            header_.nodes = 1;
            write_header();
            write_node(0, root);
        }
    }

    ~Database() { std::fclose(file_); }

    void insert(const Key &key) {
        Split split = insert_at(header_.root, key);
        if (split.happened) {
            Node root{};
            root.leaf = 0;
            root.count = 1;
            root.keys[0] = split.separator;
            root.child[0] = header_.root;
            root.child[1] = split.right;
            header_.root = allocate(root);
            write_header();
        }
    }

    void erase(const Key &key) {
        Node leaf{};
        uint32_t id = find_leaf(key, leaf);
        int pos = lower_bound(leaf, key);
        if (pos == static_cast<int>(leaf.count) || compare(leaf.keys[pos], key) != 0)
            return;
        if (leaf.keys[pos].active) {
            leaf.keys[pos].active = 0;
            write_node(id, leaf);
        }
    }

    void find(const char *index) {
        Key key{};
        std::strncpy(key.index, index, 64);
        key.value = 0;
        Node leaf{};
        find_leaf(key, leaf);
        int pos = lower_bound(leaf, key);
        bool any = false;
        for (;;) {
            while (pos < static_cast<int>(leaf.count)) {
                if (std::strcmp(leaf.keys[pos].index, index) != 0) {
                    if (!any) std::puts("null");
                    else std::putchar('\n');
                    return;
                }
                if (leaf.keys[pos].active) {
                    if (any) std::putchar(' ');
                    std::printf("%u", leaf.keys[pos].value);
                    any = true;
                }
                ++pos;
            }
            if (leaf.next == 0) break;
            read_node(leaf.next, leaf);
            pos = 0;
        }
        if (!any) std::puts("null");
        else std::putchar('\n');
    }
};
} // namespace

int main() {
    int n;
    if (std::scanf("%d", &n) != 1) return 0;
    Database db;
    char command[8], index[65];
    unsigned value;
    for (int i = 0; i < n; ++i) {
        std::scanf("%7s %64s", command, index);
        if (command[0] == 'f') {
            db.find(index);
        } else {
            std::scanf("%u", &value);
            Key key{};
            std::strncpy(key.index, index, 64);
            key.value = value;
            key.active = 1;
            if (command[0] == 'i') db.insert(key);
            else db.erase(key);
        }
    }
    return 0;
}

#include "regexp.hh"

struct ant_regexp_cache {
  struct Table {
    ant_regexp_t **slots = nullptr;
    size_t count = 0;
    size_t capacity = 0;
  };

  static constexpr size_t MaxEntries = 1024;

  Table tables[2];
  size_t entry_size = 0;
  ant_regexp_hook_t init = nullptr;
  ant_regexp_hook_t release = nullptr;

  static bool matches(const ant_regexp_t *re, uint64_t hash, const char *pattern, size_t length, uint8_t tag) {
    return re->hash == hash && re->tag == tag && re->pattern_len == length && !memcmp(re->pattern, pattern, length);
  }

  static ant_regexp_t *find(const Table &table, uint64_t hash, const char *pattern, size_t length, uint8_t tag) {
    if (!table.capacity) return nullptr;
    size_t mask = table.capacity - 1;
    for (size_t slot = hash & mask;; slot = (slot + 1) & mask) {
      ant_regexp_t *re = table.slots[slot];
      if (!re || matches(re, hash, pattern, length, tag)) return re;
    }
  }

  static void place(Table &table, ant_regexp_t *re) {
    size_t mask = table.capacity - 1, slot = re->hash & mask;
    while (table.slots[slot]) slot = (slot + 1) & mask;
    table.slots[slot] = re;
  }

  static bool insert(Table &table, ant_regexp_t *re) {
    if (table.count >= MaxEntries) return false;
    if ((table.count + 1) * 2 > table.capacity) {
      Table grown;
      grown.capacity = table.capacity ? table.capacity * 2 : 64;
      grown.count = table.count;
      grown.slots = static_cast<ant_regexp_t **>(calloc(grown.capacity, sizeof(*grown.slots)));
      if (!grown.slots) return false;
      for (size_t i = 0; i < table.capacity; i++)
        if (table.slots[i]) place(grown, table.slots[i]);
      free(table.slots);
      table = grown;
    }
    place(table, re);
    table.count++;
    re->refs++;
    return true;
  }

  static void clear(Table &table) {
    for (size_t i = 0; i < table.capacity; i++)
      if (table.slots[i]) Ant_RegExp_Release(table.slots[i]);
    free(table.slots);
    table = Table();
  }

  void age() {
    clear(tables[1]);
    tables[1] = tables[0];
    tables[0] = Table();
  }

  void admit(ant_regexp_t *re) {
    if (insert(tables[0], re) || tables[0].count < MaxEntries) return;
    age();
    insert(tables[0], re);
  }
};

ant_regexp_cache_t *Ant_RegExp_CacheCreate(size_t entry_size, ant_regexp_hook_t init, ant_regexp_hook_t release) {
  ant_regexp_cache_t *cache = new (ant::regexp::allocate(nullptr, sizeof(ant_regexp_cache_t))) ant_regexp_cache_t();
  cache->entry_size = entry_size < sizeof(ant_regexp_t) ? sizeof(ant_regexp_t) : entry_size;
  cache->init = init;
  cache->release = release;
  return cache;
}

void Ant_RegExp_CacheAge(ant_regexp_cache_t *cache) {
  if (cache) cache->age();
}

void Ant_RegExp_CacheDestroy(ant_regexp_cache_t *cache) {
  if (!cache) return;
  ant_regexp_cache::clear(cache->tables[0]);
  ant_regexp_cache::clear(cache->tables[1]);
  free(cache);
}

ant_regexp_t *Ant_RegExp_CacheGet(
  ant_regexp_cache_t *cache, const char *pattern, size_t length,
  uint32_t flags, uint8_t tag, uint64_t hash, const char **error
) {
  ant_regexp_t *re = ant_regexp_cache::find(cache->tables[0], hash, pattern, length, tag);
  if (re) return re;

  re = ant_regexp_cache::find(cache->tables[1], hash, pattern, length, tag);
  if (re) {
    ant_regexp_cache::insert(cache->tables[0], re);
    return re;
  }

  re = static_cast<ant_regexp_t *>(calloc(1, cache->entry_size + length + 1));
  const char *failure = re ? Ant_RegExp_Init(re, pattern, length, flags) : nullptr;
  if (!re || failure) {
    if (error) *error = failure;
    free(re);
    return nullptr;
  }

  char *copy = reinterpret_cast<char *>(re) + cache->entry_size;
  memcpy(copy, pattern, length);
  copy[length] = '\0';
  re->pattern = copy;
  re->pattern_len = length;
  re->hash = hash;
  re->tag = tag;
  re->release = cache->release;
  if (cache->init) cache->init(re);
  re->refs = 1;
  cache->admit(re);
  re->refs--;
  return re;
}

void Ant_RegExp_Release(ant_regexp_t *re) {
  if (!re || --re->refs) return;
  if (re->release) re->release(re);
  Ant_RegExp_Destroy(re);
  free(re);
}

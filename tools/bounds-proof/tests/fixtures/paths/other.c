typedef struct table { size_t capacity; size_t count; uint32_t* ids RWS_HAS(capacity); } table;
typedef struct plan { size_t first; size_t rows; } plan;
typedef struct writer { size_t n; table regions; plan* plan; } writer;
void shrink(writer* w) { w->regions.capacity = 0; w->regions.count = 0; }
void recount(writer* w) { w->plan->rows = w->n; }

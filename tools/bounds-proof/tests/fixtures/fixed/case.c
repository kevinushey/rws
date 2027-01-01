
typedef struct space { size_t room RWS_FIXED; size_t extra RWS_FIXED; uint8_t* data RWS_HAS(room); } space;
RWS_INITIALIZES(s, room) RWS_ENSURES(s->room == 8)
void start(space* s) { s->room = 8; s->data = malloc(8); }
RWS_INITIALIZES(s, room)
void short_space(space* s) { s->room = 8;
  s->data = malloc(7); } //!
void overwrite(space* s) { s->room = 8; s->data = NULL; } //!
RWS_INITIALIZES(s, room)
void twice(space* s) { s->room = 8; s->data = NULL;
  s->room = 4; } //!
RWS_INITIALIZES(s, room) void other_field(space* s) { s->extra = 1; } //!
RWS_INITIALIZES(s, room) void other_object(space* s, space* t) { t->room = 8; t->data = NULL; } //!
void changed(space* s);
void kept(space* s) { if (s->room != 8) return; changed(s); RWS_BOUND(s->room == 8); }
RWS_INITIALIZES(s, room) void forward(space* s) { start(s); RWS_BOUND(s->room == 8); }
RWS_REQUIRES(s->room == 0) void undeclared(space* s) { start(s); } //!
void fresh(void) { space s = { 0 }; start(&s); RWS_BOUND(s.room == 8); }
void again(void) { space s = { 0 }; start(&s); start(&s); } //!
static space make_space(void) { space s = { 0 }; start(&s); return s; }
void returned(void) { space s = make_space(); RWS_BOUND(s.room == 8); }
void wrong_return(void) { space s = make_space(); RWS_BOUND(s.room == 0); } //!

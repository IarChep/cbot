// ./ct 1: exits 7 (the pre on a template was not checked); ./ct 2 and ./ct 3: contract violation, abort
import m;
int main(int argc, char**) {
  if (argc == 2) return pre_on_template(7);
  if (argc == 3) return assert_in_template(7);
  return pre_on_plain(7);
}

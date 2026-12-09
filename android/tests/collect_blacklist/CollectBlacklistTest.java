import com.zephyr.mobile.CollectBlacklist;
import java.util.List;

public class CollectBlacklistTest {
    private static void rejected(String input) {
        try { CollectBlacklist.INSTANCE.parse(input); throw new AssertionError("accepted invalid input"); }
        catch (IllegalArgumentException expected) { }
    }
    public static void main(String[] args) {
        if (!CollectBlacklist.INSTANCE.parse("  ").isEmpty()) throw new AssertionError();
        if (!CollectBlacklist.INSTANCE.parse("14, 15,14,65535").equals(List.of(14,15,65535))) throw new AssertionError();
        for (String invalid : List.of("0", "65536", "1,,2", "-1", "1;2", "999999999999999")) rejected(invalid);
        rejected("1,".repeat(256) + "1");
        System.out.println("Collect blacklist parsing passed");
    }
}

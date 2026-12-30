// Icons drawn for the kit, in place of Gin's, which come from an icon font and have no licence there. SVG paths, scaled to the button.
#define RING(centre, top, bottom, innerTop, innerBottom, r, ri) \
    "M" centre " " top "A" r " " r " 0 1 1 " centre " " bottom "A" r " " r " 0 1 1 " centre " " top "Z" \
    "M" centre " " innerTop "A" ri " " ri " 0 1 0 " centre " " innerBottom "A" ri " " ri " 0 1 0 " centre " " innerTop "Z"
#define THIN_RING RING ("16", "0", "32", "2", "30", "16", "14")

namespace Assets
{
juce::String next      = "M2 0L16 15L2 30L0 28L12 15L0 2Z";
juce::String prev      = "M14 0L0 15L14 30L16 28L4 15L16 2Z";
juce::String add       = THIN_RING "M15 8H17V15H24V17H17V24H15V17H8V15H15Z";
juce::String del       = THIN_RING "M8 15H24V17H8Z";
juce::String browse    = "M0 2H12L16 6H32V28H0ZM2 4V26H30V8H15L11 4Z";
juce::String menu      = "M0 0H28V4H0ZM0 10H28V14H0ZM0 20H28V24H0Z";
juce::String info      = THIN_RING "M14.5 7H17.5V10H14.5ZM14.5 13H17.5V25H14.5Z";
juce::String voice     = "M16 0L32 7L16 14L0 7ZM0 13L16 20L32 13V16L16 23L0 16ZM0 22L16 29L32 22V25L16 32L0 25Z";
juce::String cpu       = "M6 6H26V26H6ZM9 9V23H23V9ZM12 12H20V20H12ZM10 0H12V4H10ZM15 0H17V4H15ZM20 0H22V4H20ZM10 28H12V32H10ZM15 28H17V32H15ZM20 28H22V32H20Z"
                         "M0 10H4V12H0ZM0 15H4V17H0ZM0 20H4V22H0ZM28 10H32V12H28ZM28 15H32V17H28ZM28 20H32V22H28Z";
juce::String power     = "M14.5 0H17.5V15H14.5ZM10 3V6.5A11 11 0 1 0 22 6.5V3A14 14 0 1 1 10 3Z";
juce::String panic     = "M16 0L32 28H0ZM14.5 9V19H17.5V9ZM14.5 21.5V24.5H17.5V21.5Z";
juce::String retrigger = "M27 5V13H19L22 10A9 9 0 1 0 25 18H28A12 12 0 1 1 24 8Z";
juce::String caretDown = "M0 0H20L10 11Z";
juce::String disk      = "M0 0H24L30 6V30H0ZM4 4V12H20V4ZM15 16A5 5 0 1 0 15 26A5 5 0 1 0 15 16Z";
juce::String pencil    = "M0 32L2 23L20 5L27 12L9 30ZM22 3L25 0L32 7L29 10Z";
juce::String undo      = "M0 0L4 4A13 13 0 1 1 4 23L6.500 20.500A9.500 9.500 0 1 0 6.500 6.500L10 10H0Z";
juce::String redo      = "M27 0L23 4A13 13 0 1 0 23 23L20.500 20.500A9.500 9.500 0 1 1 20.500 6.500L17 10H27Z";
juce::String bipolar   = THIN_RING "M16 6L23 13H9ZM16 26L9 19H23Z";
} // namespace Assets

#undef THIN_RING
#undef RING

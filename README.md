Driver code written by following this video: https://www.youtube.com/watch?v=j1ve8mYjUoU.
Small changes made here and there. Mostly custom main demo, with user input and two input helper functions.

# Changes made: 

    -Removed IPv6 stuff
    -Removed Kconfig
    -Added ssid and password entry by command line.
    -Added automatic recovery of credential data from NVS internals
    -Easy to add more command line commands

# Program loop:
```mermaid
---
config:
    flowchart:
        curve: step
        layout: elk
        htmlLabels: false
        
---
flowchart TD
    A(["Start prog"])
    A --> B{"Check NVS for existing WiFi config"}
    B --> |Didn't find config| D["Prompt user for credentials"]
    D --> F["`Start WiFi driver with new credentials (Write to flash, even if doesn't connect. Will keep creds for next restart. Allows preprogramming of creds.)`"]
    B --> |Found config| C["Give user 3 seconds to press enter; Pressing indicates they want to enter new credentials"]
    C --> |"User presses enter"| D
    C --> |"User waits 3s"| E["Start WiFi driver with found credentials (stored in RAM to conserve NVS writes)"]
    
    F --> |"Connection fails"| A
    F --> |"WiFi connected"| G["Superloop (Check if still connected, offer reconnect and other options)"]
    G --> |"Do nothing"| G
    G --> |"type 'reconnect'"| D
```

import math
import pygame
import serial
import time

# constants
BUTTONS = {"JCON_UP", "JCON_DOWN", "JCON_LEFT", "JCON_RIGHT", "DUP", "DDOWN", "DLEFT", "DRIGHT", "SR", "SL", "MINUS"}

SERIAL_PORT = "/dev/tty.usbmodem21401" # replace with current serial port
FRICTION_CONSTANT = 0.9 # slow down current velocity and recenter position on release
ACCELERATION_CONSTANT = 0.007 # velocity added per frame
KICK_CONSTANT = 0.2 # kick to simulate a tap
FPS = 60

MOVE_KEYS = {
    # determines direction of motion
    pygame.K_w: (1, 0),
    pygame.K_s: (-1, 0),
    pygame.K_a: (0, 1),
    pygame.K_d: (0, -1)
}

KEYS = {
    pygame.K_w: (False, 0),
    pygame.K_a: (False, 0),
    pygame.K_s: (False, 0),
    pygame.K_d: (False, 0),
    pygame.K_h: (False, 0),
    pygame.K_j: (False, 0),
    pygame.K_k: (False, 0),
    pygame.K_l: (False, 0),
    pygame.K_y: (False, 0),
    pygame.K_u: (False, 0),
    pygame.K_1: (False, 0)
}

vel_x = 0
vel_y = 0
pos_x = 0 # -1 to 1
pos_y = 0 # -1 to 1

# initialize serial connection and pygame
ser = serial.Serial(SERIAL_PORT, 115200) 

pygame.init()
screen = pygame.display.set_mode((640, 480))
pygame.display.set_caption("Keyboard Demo")

clock = pygame.time.Clock()

running = True
while running:
    for event in pygame.event.get():
        if event.type == pygame.QUIT:
            running = False
        elif event.type == pygame.KEYDOWN:
            if event.key in KEYS:
                KEYS[event.key] = (True, time.time())
            if event.key in MOVE_KEYS:
                pos_x += KICK_CONSTANT * MOVE_KEYS[event.key][0]
                pos_y += KICK_CONSTANT * MOVE_KEYS[event.key][1]
        elif event.type == pygame.KEYUP:
            if event.key in KEYS:
                KEYS[event.key] = (False, 0)

    # fix frame rate
    clock.tick(FPS)

    x_input = MOVE_KEYS[pygame.K_w][0] * KEYS[pygame.K_w][0] + MOVE_KEYS[pygame.K_s][0] * KEYS[pygame.K_s][0]
    y_input = MOVE_KEYS[pygame.K_a][1] * KEYS[pygame.K_a][0] + MOVE_KEYS[pygame.K_d][1] * KEYS[pygame.K_d][0]

    input_length = math.hypot(x_input, y_input)
    if input_length:
        # scale acceleration by input len
        vel_x += ACCELERATION_CONSTANT * x_input / input_length
        vel_y += ACCELERATION_CONSTANT * y_input / input_length

    vel_x *= FRICTION_CONSTANT
    vel_y *= FRICTION_CONSTANT

    # change position based on velocity, apply friction if no input to recenter
    pos_x = pos_x * (1 if x_input else FRICTION_CONSTANT) + vel_x
    pos_y = pos_y * (1 if y_input else FRICTION_CONSTANT) + vel_y

    # normalize the stick within the unit circle
    radius = math.hypot(pos_x, pos_y)
    if radius > 1: 
        # forces radius to 1
        pos_x /= radius
        pos_y /= radius

        # equivalent to [v_x, v_y] dot [x, y] -> if > 0, pointing outward
        outward = sum(v * p for v, p in zip((vel_x, vel_y), (pos_x, pos_y)))
        if outward > 0:
            vel_x -= outward * pos_x
            vel_y -= outward * pos_y

    # return controller state report over serial to rpi pico w
    report = f"{pos_x:.4f},{pos_y:.4f},{int(KEYS[pygame.K_h][0])},{int(KEYS[pygame.K_j][0])},{int(KEYS[pygame.K_k][0])},{int(KEYS[pygame.K_l][0])},{int(KEYS[pygame.K_y][0])},{int(KEYS[pygame.K_u][0])},{int(KEYS[pygame.K_1][0])}\n"
    ser.write(report.encode())


pygame.quit()
ser.close()